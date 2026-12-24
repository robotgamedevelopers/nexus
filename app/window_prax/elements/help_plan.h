// Where everything of the help sheet goes, for a window's size (v1.0.80 src/help_sheet.h). Pure: no clock, no kit; the
// widths of the text come from the caller (help_sheet.cpp).
#pragma once

#include "pr/color.h"
#include "pr/vec.h"

#include <cstddef>
#include <string>
#include <vector>

namespace nexus::app::window_prax {

struct HelpRow {
    std::vector<std::string> keys;   // what each key or form reads, one key drawn for each
    std::string text;                // what it does
};
struct HelpGroup {
    std::string title;
    std::vector<HelpRow> rows;
};
struct HelpSection {
    std::string title;
    std::vector<HelpGroup> groups;
};

// Sizes are points at the reference window; lengths are ems of the row text (window_help.star _HELP_LAYOUT).
struct HelpLayoutStyle {
    float referenceWidth = 0, referenceHeight = 0, minScale = 0, maxScale = 0;
    float titleSize = 0, introSize = 0, sectionSize = 0, headingSize = 0, keySize = 0, textSize = 0;
    float titleWeight = 0, sectionWeight = 0, headingWeight = 0, keyWeight = 0, textWeight = 0;
    float lineHeight = 0, rowGap = 0, headingGap = 0, groupGap = 0, sectionGap = 0, introGap = 0;
    float margin = 0, columnGap = 0, keyGap = 0, maxColumns = 0;
    float pillPaddingX = 0, pillPaddingY = 0, pillRadius = 0, pillGap = 0;
};

struct HelpColors {
    PrColor background{}, title{}, intro{}, section{}, heading{}, key{}, keyFill{}, text{}, rule{};
};

struct HelpSheet {
    std::string title, intro;
    std::vector<std::string> closeKeys;
    std::string closeText;
    std::vector<HelpSection> sections;
    HelpLayoutStyle layout;
    HelpColors colors;
};

// The type sizes for a window, in px: the sizes at the reference window times the window's scale (its width and height
// against the reference, the smaller, within min and max) and the text scale k.
struct HelpType {
    float scale = 1;            // the window's scale, before k
    float title = 0, intro = 0, section = 0, heading = 0, key = 0, text = 0;
    float em = 0;               // the row text's size: every other length is in these
    float line(float size, const HelpLayoutStyle& s) const { return size * s.lineHeight; }
};
HelpType helpType(const HelpLayoutStyle& style, PrVec2 extent, float k);

// What the layout needs measured, in px at the HelpType's sizes. By section, and by section and group: the key column,
// wide enough for nearly every row (a rare wider row's keys wrap within it), and the widest description. A group lines
// its rows up on its own key column, so one long key widens only its group.
struct HelpMeasure {
    std::vector<float> keyWidth, textWidth;
    std::vector<std::vector<float>> groupKeyWidth, groupTextWidth;
};

// A key column from its rows' key cells: the widest, unless a few rows are much wider than the rest, when it is the
// widest of the rest.
float helpKeyColumn(std::vector<float> cells);

// Columns are as many as fit, up to maxColumns: with two or more the sections stand side by side, each taking the
// columns that make the tallest column least; with one they stack. A section's groups keep their order, flowing down.
struct HelpPlan {
    HelpType type;
    float margin = 0, columnGap = 0, keyGap = 0;
    std::vector<float> keyColumn;                    // by section
    std::vector<std::vector<float>> groupKeyColumn;  // by section, by group
    float column = 0;                                // a column's width
    int columns = 1;
    float left = 0;                                  // the sheet's left edge, in the window
    float width = 0;
    bool stacked = false;
    std::vector<int> sectionColumns;
    std::vector<std::vector<int>> groupColumn;       // the column (within the section) each group stands in
    float height = 0;                                // margins included, as planned (no row wraps)
};

float helpGroupHeight(const HelpGroup& group, const HelpPlan& plan, const HelpLayoutStyle& style);

HelpPlan planHelp(const HelpSheet& sheet, const HelpMeasure& measured, PrVec2 extent, float k);

}  // namespace nexus::app::window_prax
