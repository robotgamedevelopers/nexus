// v1 parity, PORTS row 40 (v1 1.0.72, PR #1911): narrow header tabs stay beside the clock, and the selected tab is
// revealed after resizing. Drives v2's home for the row, app/window/chrome.cpp TabStrip::compute_layout, with the
// fixture in tests/fixtures/v1-parity/row-40 (see its README for the v1 source lines each case comes from).
//
// Usage: v1_parity_row40_narrow_header <fixture-dir>
// Exit 0 when every case holds, 1 when any fails, 2 when the fixture cannot be read.
//
// Coordinates: StripLayout's TabRect x and clock_x are taken as drawn window coordinates (what v2 hands the renderer
// today). When v2 ports the v1 scroll lane it must report the drawn positions (x minus the lane's scroll), or this
// test must be taught the new field; either way the expectations below stay v1's.
#include "chrome.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::window;

int failures = 0;
int checks = 0;

void check(bool ok, const std::string& kase, const std::string& what) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("FAIL %s: %s\n", kase.c_str(), what.c_str());
    }
}

using Row = std::map<std::string, std::string>;

bool readTsv(const std::string& path, std::vector<Row>* out) {
    std::ifstream in(path);
    if (!in) return false;
    std::string line;
    std::vector<std::string> head;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        std::vector<std::string> cells;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, '\t')) cells.push_back(cell);
        if (head.empty()) {
            head = cells;
            continue;
        }
        if (cells.size() != head.size()) return false;
        Row r;
        for (std::size_t i = 0; i < head.size(); ++i) r[head[i]] = cells[i];
        out->push_back(std::move(r));
    }
    return !head.empty();
}

std::string fmt(float v) {
    char b[48];
    std::snprintf(b, sizeof b, "%.2f", static_cast<double>(v));
    return b;
}

void layoutCase(const Row& r) {
    const std::string& kase = r.at("case");
    const std::string& form = r.at("form");
    const bool dashboard = r.at("groups") == "dashboard+ai";
    const int aiCount = std::atoi(r.at("ai_count").c_str());
    const float width = std::strtof(r.at("width").c_str(), nullptr);
    const std::size_t selected = static_cast<std::size_t>(std::atoi(r.at("selected_index").c_str()));
    const std::string& account = r.at("account_caption");
    const std::string& expectClock = r.at("expect_clock");

    ChromeConfig cfg;
    cfg.is_ipados = false;  // v1 narrowHeader's pad has no + (no newTerminalButton)
    cfg.show_overlay_clock = form != "single";
    const FormFactor ff = form == "pad" ? FormFactor::Tablet : FormFactor::Desktop;
    const SafeInsets safe{};

    TabStrip strip;
    std::uint64_t id = 1;
    if (dashboard) {
        TabState t;
        t.tab_id = id++;
        t.group = TabGroup::Dashboard;
        t.title = "Dashboard";
        check(strip.add_tab(t).is_ok(), kase, "add Dashboard tab");
    }
    for (int i = 1; i <= aiCount; ++i) {
        TabState t;
        t.tab_id = id++;
        t.group = TabGroup::Ai;
        t.title = "F" + std::to_string(i);  // v1 titled(aisNamed(18))
        check(strip.add_tab(t).is_ok(), kase, "add AI tab");
    }
    check(selected < strip.tabs().size(), kase, "selected index in range");
    if (selected >= strip.tabs().size()) return;
    const std::uint64_t selectedId = strip.tabs()[selected].tab_id;
    check(strip.select_tab(selectedId).is_ok(), kase, "select tab");

    // A resize: one layout at the prior width, then ONE at the new width (v1: the reveal holds on that frame).
    if (r.at("prior_width") != "-") {
        (void)strip.compute_layout(cfg, std::strtof(r.at("prior_width").c_str(), nullptr), safe, ff);
    }
    const StripLayout lay = strip.compute_layout(cfg, width, safe, ff);
    check(lay.visible, kase, "header strip visible");
    if (!lay.visible) return;

    if (expectClock != "-")
        check(lay.show_clock == (expectClock == "1"), kase,
              std::string("clock ") + (expectClock == "1" ? "shown" : "absent") + " (v1 narrowHeader)");

    // The lane ends at the clock's left edge (v1 `end`), else at the window's right edge.
    const float end = lay.show_clock ? lay.clock_x : width - safe.right;
    check(end <= width + 1, kase, "clock's left edge inside the window: clock_x=" + fmt(lay.clock_x) +
                                      " width=" + fmt(width));

    const TabRect* sel = nullptr;
    for (const TabRect& t : lay.tabs)
        if (t.tab_id == selectedId) sel = &t;
    check(sel != nullptr && sel->selected, kase, "selected tab laid out and marked selected");
    if (sel == nullptr) return;
    check(sel->x >= -1 && sel->x + sel->w <= end + 1, kase,
          "selected tab fully visible beside the clock: [" + fmt(sel->x) + ", " + fmt(sel->x + sel->w) +
              "] not inside [0, " + fmt(end) + "]");

    // Nothing in the header lies past the window (v1: window right <= width + 1).
    if (lay.show_plus)
        check(lay.plus_x + lay.plus_w <= end + 1, kase, "+ beside the tabs, inside the lane");

    // None under the clock: with a clock, every tab drawn on screen ends at or before the clock's left edge. v2's
    // StripLayout has no lane clip, so a rect straddling or behind the clock is drawn under it. (Without a clock a tab
    // cut by the window edge is v1's lane clip, allowed.)
    for (const TabRect& t : lay.tabs) {
        if (!lay.show_clock) break;
        const bool straddles = t.x < end - 1 && t.x + t.w > end + 1;
        const bool behindClock = t.x >= end - 1 && t.x < width;
        if (straddles || behindClock) {
            check(false, kase, "tab " + std::to_string(t.tab_id) + " at [" + fmt(t.x) + ", " + fmt(t.x + t.w) +
                                   "] is under the clock / past the lane end " + fmt(end));
            break;
        }
    }

    // The case really is narrow (v1: the lane has a positive scroll range); a sanity check on the fixture.
    float content = 0;
    for (const TabRect& t : lay.tabs) content += t.w;
    check(content > end, kase, "fixture sanity: the tabs overflow the lane");

    if (account != "-") {
        // v1: the selected tab is as wide as the wider of its title and its account button, which lies inside it.
        // v2's TabState carries no account caption, so this cannot be expressed against v2 today.
        check(false, kase, "account caption '" + account +
                               "' inside the selected tab: v2 TabState/TabRect have no account caption");
    }
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <fixture-dir>\n", argv[0]);
        return 2;
    }
    const std::string dir = argv[1];
    std::vector<Row> layouts, budget, reveal;
    if (!readTsv(dir + "/layout-cases.tsv", &layouts) || !readTsv(dir + "/clock-budget.tsv", &budget) ||
        !readTsv(dir + "/reveal-offset.tsv", &reveal)) {
        std::fprintf(stderr, "cannot read the row-40 fixture in %s\n", dir.c_str());
        return 2;
    }
    for (const Row& r : layouts) layoutCase(r);

    // v1's exact clock budget (view.cpp 2397-2406) and reveal offset (2420) need v2 to expose the clock's width and
    // the lane's scroll offset. StripLayout has neither today, so these cases are reported, not driven: each counts
    // as a failure until v2 grows the fields, so the row cannot pass with them silently unchecked.
    for (const Row& r : budget)
        check(false, "clock-budget/" + r.at("case"),
              "v2 StripLayout has no clock width or lane width (want clock_width=" + r.at("clock_width") +
                  " lane_after=" + r.at("lane_after") + ")");
    for (const Row& r : reveal)
        check(false, "reveal-offset/" + r.at("case"),
              "v2 StripLayout has no lane scroll offset (want offset=" + r.at("offset") + ")");

    std::printf("row 40: %d checks, %d failed (%zu layout, %zu clock-budget, %zu reveal cases)\n", checks, failures,
                layouts.size(), budget.size(), reveal.size());
    parity_line("v1_parity_row40_narrow_header", checks - failures, failures);
    return failures ? 1 : 0;
}
