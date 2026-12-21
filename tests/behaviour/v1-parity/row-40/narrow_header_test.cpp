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
#include "window_shell.h"

#include <cstdio>
#include <cmath>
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
    cfg.clock_text = "Fri 27 Nov 10:45 AM";
    if (account != "-") cfg.account_caption = account;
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

    const float end = lay.lane_x + lay.lane_width;
    check(lay.lane_x >= 0 && lay.lane_width > 0 && lay.scroll_range > 0, kase, "scrollable tab lane");
    if (lay.show_clock) {
        check(end <= lay.clock_x && lay.clock_width > 0 && lay.clock_x + lay.clock_width <= width + 1,
              kase, "clock visible inside the window after the lane");
    }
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

    // Full bounds drive reordering. The renderer clips all groups to this same lane.
    for (const auto& raw : lay.tabs) {
        const auto t = lay.clipped_tab(raw);
        check(t.x >= lay.lane_x - 1 && t.x + t.w <= end + 1, kase, "paint stays in lane");
        if (raw.selected) check(std::abs(t.w - raw.w) <= 1, kase, "selected tab fully painted");
    }

    // The case really is narrow (v1: the lane has a positive scroll range); a sanity check on the fixture.
    float content = 0;
    for (const TabRect& t : lay.tabs) content += t.w;
    check(content > end, kase, "fixture sanity: the tabs overflow the lane");

    if (account != "-") {
        // v1: the selected tab is as wide as the wider of its title and its account button, which lies inside it.
        check(lay.account_caption == account && lay.account_width > 0 && lay.account_x >= sel->x &&
              lay.account_x + lay.account_width <= sel->x + sel->w + 1, kase, "account fits selected tab");
    }
}

void nativeHeader() {
    ChromeConfig cfg;
    cfg.clock_text = "Fri 27 Nov 10:45 AM";
    WindowShell shell(cfg, PlatformAuthKind::AppleLocalAuthentication, 600.0, false);
    shell.set_viewport(FormFactor::Desktop, 390, 500);
    for (std::uint64_t id = 1; id <= 6; ++id) {
        TabState tab;
        tab.tab_id = id;
        tab.session_id = id;
        tab.title = "F" + std::to_string(id);
        check(shell.open_tab(tab).is_ok(), "native", "open tab");
    }
    check(shell.select_tab(1, 0).is_ok(), "native", "select first");
    const auto frame = shell.render_active_frame(1, nullptr, "Untitled", true);
    bool clipped = false, painted = false, in_lane = false;
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        const auto& cmd = frame.cmds[i];
        if (cmd.kind == DrawCmdKind::ClipPush) in_lane = cmd.rect.w > 0 && cmd.rect.w < 230;
        if (cmd.kind == DrawCmdKind::ClipPop) in_lane = false;
        if (cmd.text == "F1") clipped = in_lane;
        if (cmd.text == *cfg.clock_text)
            painted = !in_lane && cmd.clip_text_to_rect && cmd.rect.x + cmd.rect.w <= 390;
    }
    check(clipped && painted, "native", "lane clipped independently of clock");
    // The third pill would cover this point without lane hit testing.
    (void)shell.click(255, 24, 1);
    check(shell.tab_strip().active_tab_id() == 1, "native", "clock click cannot select hidden tab");
}

void scrollAndResize() {
    ChromeConfig cfg;
    cfg.clock_text = "Fri 27 Nov 10:45 AM";
    cfg.account_caption = "Long account name";
    const SafeInsets safe{0, 10, 0, 18};
    TabStrip strip;
    for (std::uint64_t id = 1; id <= 8; ++id) {
        TabState t;
        t.tab_id = id;
        t.title = "AI";
        check(strip.add_tab(t).is_ok(), "scroll", "add AI");
    }
    check(strip.select_tab(8).is_ok(), "scroll", "select last");
    const auto frame = [&](float width) {
        return strip.compute_layout(cfg, width, safe, FormFactor::Desktop);
    };
    const auto initial = frame(450);
    check(initial.scroll_offset > 40 && initial.tabs.back().w > initial.tabs.front().w,
          "scroll", "account expands selected pill");
    strip.scroll_by(-40);
    const auto moved = frame(450);
    check(std::abs(initial.scroll_offset - moved.scroll_offset - 40) < 0.01f,
          "scroll", "manual scroll survives stable frame");
    const auto resized = frame(300);
    const auto& last = resized.tabs.back();
    check(last.x >= safe.left - 0.01f && last.x + last.w <= resized.lane_x + resized.lane_width + 0.01f &&
          resized.clock_x + resized.clock_width <= 300 - safe.right + 0.01f,
          "scroll", "resize reveals selection inside safe area");
    check(strip.select_tab(1).is_ok(), "scroll", "select first");
    const auto first = frame(300);
    check(first.tabs.front().x >= safe.left - 0.01f && first.tabs.front().x + first.tabs.front().w <=
          first.lane_x + first.lane_width + 0.01f, "scroll", "selection reveals first on same frame");
}

}  // namespace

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
    scrollAndResize();
    nativeHeader();

    for (const Row& r : budget) {
        const auto v = [&](const char* key) { return std::stof(r.at(key)); };
        const float reserve = r.at("span_measured") == "1" ? v("span_right") - v("span_left") : 0;
        const auto b = budget_clock(v("lane_width"), reserve, v("clock_advance"),
                                    v("margin_left_in"), v("margin_right_in"));
        const auto verify = [&](float actual, const char* key) {
            check(std::abs(actual - v(key)) < 0.001f, "clock-budget/" + r.at("case"), key);
        };
        verify(b.width, "clock_width");
        verify(b.margin_left, "margin_left");
        verify(b.margin_right, "margin_right");
        verify(b.lane_after, "lane_after");
    }
    for (const Row& r : reveal) {
        const auto v = [&](const char* key) { return std::stof(r.at(key)); };
        const auto offset = reveal_offset(v("previous_scroll"), v("span_left"), v("span_right"), v("lane_width"));
        check(std::abs(offset - v("offset")) < 0.001f, "reveal-offset/" + r.at("case"), "offset");
    }

    std::printf("row 40: %d checks, %d failed (%zu layout, %zu clock-budget, %zu reveal cases)\n", checks, failures,
                layouts.size(), budget.size(), reveal.size());
    return failures ? 1 : 0;
}
