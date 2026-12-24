// Carried from v1.0.80 src/help_sheet.cpp: helpType, helpGroupHeight, helpKeyColumn and planHelp, less the banner.
#include "help_plan.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>

namespace nexus::app::window_prax {

HelpType helpType(const HelpLayoutStyle& s, PrVec2 extent, float k) {
    HelpType t;
    const float byWidth = extent.x / std::max(1.0f, s.referenceWidth);
    const float byHeight = extent.y / std::max(1.0f, s.referenceHeight);
    t.scale = std::clamp(std::min(byWidth, byHeight), s.minScale, s.maxScale);
    const float f = t.scale * k;
    t.title = s.titleSize * f;
    t.intro = s.introSize * f;
    t.section = s.sectionSize * f;
    t.heading = s.headingSize * f;
    t.key = s.keySize * f;
    t.text = s.textSize * f;
    t.em = t.text;
    return t;
}

float helpGroupHeight(const HelpGroup& group, const HelpPlan& plan, const HelpLayoutStyle& s) {
    const auto& t = plan.type;
    const float rows = float(group.rows.size());
    const float row = t.line(std::max(t.text, t.key), s);
    return t.line(t.heading, s) + s.headingGap * t.em + rows * row + std::max(0.0f, rows - 1) * s.rowGap * t.em;
}

float helpKeyColumn(std::vector<float> cells) {
    if (cells.empty()) return 0;
    std::sort(cells.begin(), cells.end());
    const float most = cells.back();
    // Nine rows in ten set the column, unless the widest is within a fifth of it.
    const float usual = cells[std::size_t(std::floor(0.9 * double(cells.size() - 1)))];
    return most <= usual * 1.2f ? most : usual;
}

namespace {

// The least tallest column when `heights` (a section's groups, in order) flow down `columns` columns, each group whole
// and in order, `gap` between groups in a column; and where each group goes. A linear partition, by dynamic programming:
// a sheet has a few groups.
float partition(const std::vector<float>& heights, int columns, float gap, std::vector<int>& placed) {
    const int n = int(heights.size());
    placed.assign(std::size_t(n), 0);
    if (n == 0) return 0;
    columns = std::clamp(columns, 1, n);
    const auto span = [&](int from, int to) {     // groups [from, to) in one column
        float h = 0;
        for (int i = from; i < to; ++i) h += heights[std::size_t(i)] + (i > from ? gap : 0);
        return h;
    };
    constexpr float kNone = std::numeric_limits<float>::infinity();
    // best[c][i]: the least tallest column for the first i groups in c columns; cut[c][i]: where the last column starts.
    std::vector<std::vector<float>> best(std::size_t(columns + 1), std::vector<float>(std::size_t(n + 1), kNone));
    std::vector<std::vector<int>> cut(std::size_t(columns + 1), std::vector<int>(std::size_t(n + 1), 0));
    best[0][0] = 0;
    for (int c = 1; c <= columns; ++c)
        for (int i = 1; i <= n; ++i)
            for (int j = c - 1; j < i; ++j) {
                const float v = std::max(best[std::size_t(c - 1)][std::size_t(j)], span(j, i));
                if (v < best[std::size_t(c)][std::size_t(i)]) {
                    best[std::size_t(c)][std::size_t(i)] = v;
                    cut[std::size_t(c)][std::size_t(i)] = j;
                }
            }
    for (int c = columns, i = n; c > 0; --c) {
        const int j = cut[std::size_t(c)][std::size_t(i)];
        for (int g = j; g < i; ++g) placed[std::size_t(g)] = c - 1;
        i = j;
    }
    return best[std::size_t(columns)][std::size_t(n)];
}

} // namespace

HelpPlan planHelp(const HelpSheet& sheet, const HelpMeasure& measured, PrVec2 extent, float k) {
    const auto& s = sheet.layout;
    HelpPlan plan;
    plan.type = helpType(s, extent, k);
    const float em = plan.type.em;
    // The margin stays a share of a small window, so that the sheet keeps its room.
    plan.margin = std::min(s.margin * em, std::max(16.0f, extent.x * 0.06f));
    plan.columnGap = s.columnGap * em;
    plan.keyGap = s.keyGap * em;
    const std::size_t sections = sheet.sections.size();
    plan.keyColumn.assign(sections, 0);
    plan.column = 0;
    for (std::size_t i = 0; i < sections && i < measured.keyWidth.size() && i < measured.textWidth.size(); ++i) {
        plan.keyColumn[i] = std::ceil(measured.keyWidth[i]);
        plan.column = std::max(plan.column, std::ceil(plan.keyColumn[i] + plan.keyGap + measured.textWidth[i]));
    }
    // Measured by group, each group has its own key column, and a column is as wide as its widest group needs.
    const bool byGroup = measured.groupKeyWidth.size() == sections && measured.groupTextWidth.size() == sections;
    if (byGroup) {
        plan.column = 0;
        plan.groupKeyColumn.assign(sections, {});
        for (std::size_t i = 0; i < sections; ++i) {
            const auto& keys = measured.groupKeyWidth[i];
            const auto& texts = measured.groupTextWidth[i];
            for (std::size_t g = 0; g < keys.size() && g < texts.size(); ++g) {
                plan.groupKeyColumn[i].push_back(std::ceil(keys[g]));
                plan.column = std::max(plan.column, std::ceil(keys[g] + plan.keyGap + texts[g]));
            }
        }
    }
    // A popup card: the margin inside it, and the same again between it and the window's edge.
    const float room = std::max(1.0f, extent.x - 4 * plan.margin);
    const int most = std::max(1, int(s.maxColumns));
    plan.columns = std::clamp(int(std::floor((room + plan.columnGap) / (plan.column + plan.columnGap))), 1, most);
    const float groupGap = s.groupGap * em;
    std::vector<std::vector<float>> heights(sections);
    for (std::size_t i = 0; i < sections; ++i)
        for (const auto& group : sheet.sections[i].groups) heights[i].push_back(helpGroupHeight(group, plan, s));
    plan.groupColumn.assign(sections, {});
    plan.sectionColumns.assign(sections, 1);
    const auto& t = plan.type;
    const float header = t.line(t.title, s) + t.line(t.intro, s) + s.introGap * em;
    // A section with no title draws no heading (the shipped sheet: one section, its groups flowing down the columns).
    const auto sectionHead = [&](std::size_t i) {
        return sheet.sections[i].title.empty() ? 0.0f : t.line(t.section, s) + s.sectionGap * em;
    };
    float tallestHead = 0;
    for (std::size_t i = 0; i < sections; ++i) tallestHead = std::max(tallestHead, sectionHead(i));
    if (plan.columns < 2 || int(sections) > plan.columns || sections == 0) {
        // Narrow: one column, the sections one under the other.
        plan.stacked = true;
        plan.columns = 1;
        plan.column = std::min(plan.column, room);
        for (auto& key : plan.keyColumn) key = std::min(key, plan.column * 0.55f);
        for (auto& group : plan.groupKeyColumn)
            for (auto& key : group) key = std::min(key, plan.column * 0.55f);
        float height = header;
        for (std::size_t i = 0; i < sections; ++i) {
            height += sectionHead(i) + partition(heights[i], 1, groupGap, plan.groupColumn[i]);
            if (i + 1 < sections) height += 2 * groupGap;
        }
        plan.height = height + 2 * plan.margin;
    } else {
        // Wide: the sections side by side. Every split of the columns among them is tried (one each at least), and the
        // one whose tallest column is least taken; a tie keeps the earlier sections narrower.
        std::vector<int> split(sections, 1), best;
        float bestHeight = std::numeric_limits<float>::infinity();
        const std::function<void(std::size_t, int)> walk = [&](std::size_t i, int left) {
            if (i + 1 == sections) {
                split[i] = left;
                float tallest = 0;
                std::vector<int> scratch;
                for (std::size_t j = 0; j < sections; ++j)
                    tallest = std::max(tallest, partition(heights[j], split[j], groupGap, scratch));
                if (tallest < bestHeight - 0.5f) {
                    bestHeight = tallest;
                    best = split;
                }
                return;
            }
            for (int c = 1; c <= left - int(sections - i - 1); ++c) {
                split[i] = c;
                walk(i + 1, left - c);
            }
        };
        walk(0, plan.columns);
        plan.sectionColumns = best;
        for (std::size_t i = 0; i < sections; ++i) partition(heights[i], best[i], groupGap, plan.groupColumn[i]);
        plan.height = header + tallestHead + bestHeight + 2 * plan.margin;
    }
    plan.width = float(plan.columns) * plan.column + float(plan.columns - 1) * plan.columnGap;
    plan.left = std::max(plan.margin, std::floor((extent.x - plan.width) / 2));
    return plan;
}

}  // namespace nexus::app::window_prax
