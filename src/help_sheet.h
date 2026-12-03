// The help sheet (/help, the policy's help_keys): a popup card over the darkened window (it began as a full-window
// overlay; Glenn, 2026-12-02: "Maybe just fit it in as a popup over the overlay?"), the slash commands and the
// keyboard side by side, each grouped by function (Glenn, 2026-12-01: "I suggest a full screen popup over the whole
// page, with cancel on ESC to leave it. And separate out a nice display of the slash commands and the keyboard
// commands, grouped nicely by function if possible."). The client policy's help event (policy/rules/client/window.star
// _help_sheet) gives the sheet as data, made from the live command table and key bindings; this reads it and plans its
// layout for a window's size. Drawn by view.cpp (Builder::helpSheet), its input taken by FrameHost::event while it is
// open (helpTakes in view.h).
//
// Pure: no clock, no files; the text's widths come from the caller.
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "pr/color.h"
#include "pr/vec.h"
#include "style.h"

namespace nexus {

namespace policy {
class Host;
}

struct HelpRow {
    std::string id;                 // the command (/clear) or the key row (send_now) it is: what places it in a group
    std::vector<std::string> keys;  // what each key or form reads, one key drawn for each
    std::vector<std::string> chords;// the bindings it stands for ("Command+Shift+C"): empty for a command
    std::string text;               // what it does, short and plain
};

struct HelpGroup {
    std::string title;
    std::vector<HelpRow> rows;
};

struct HelpSection {
    std::string id, title;
    std::vector<HelpGroup> groups;
};

// The look and layout numbers (window.star _HELP_LAYOUT; docs/ui-configuration.md "The help sheet"). Sizes are points
// at the reference window; lengths are ems of the row text.
struct HelpLayoutStyle {
    float referenceWidth = 1728, referenceHeight = 1117, minScale = 0.8f, maxScale = 1.5f;
    float titleSize = 36, introSize = 22, sectionSize = 27, headingSize = 20, keySize = 20, textSize = 20;
    float titleWeight = 700, sectionWeight = 700, headingWeight = 700, keyWeight = 600, textWeight = 400;
    float lineHeight = 1.4f, rowGap = 0.45f, headingGap = 0.55f, groupGap = 1.6f, sectionGap = 0.9f, introGap = 2.2f;
    float margin = 2.0f, columnGap = 2.6f, keyGap = 1.1f, maxColumns = 4;
    float pillPaddingX = 0.42f, pillPaddingY = 0.08f, pillRadius = 0.32f, pillGap = 0.35f;
    // The banner (helpBanner): its height at most a share of the window's, and at least this many ems while there is
    // room; where its word starts and ends across the image, and how much of the image past the word a crop keeps (shares
    // of its width); its fades into the sheet at each edge (shares of the drawn image's width or height); its gap above
    // the intro (ems).
    float bannerMaxHeight = 0.2f, bannerMinHeight = 5, bannerWordLeft = 0.031f, bannerWordRight = 0.37f;
    float bannerKeep = 0.1f, bannerFadeLeft = 0.025f, bannerFadeRight = 0.16f, bannerFadeTop = 0.14f;
    float bannerFadeBottom = 0.38f, bannerGap = 0.5f;
    bool operator==(const HelpLayoutStyle&) const = default;
};

struct HelpColors {
    PrColor background{0.047f, 0.059f, 0.075f, 1}, title{0.95f, 0.95f, 0.95f, 1}, intro{0.75f, 0.75f, 0.76f, 1},
        section{0.95f, 0.95f, 0.95f, 1}, heading{0.53f, 0.77f, 1, 1}, key{0.98f, 0.98f, 0.98f, 1},
        keyFill{0.19f, 0.19f, 0.2f, 1}, text{0.66f, 0.67f, 0.68f, 1}, rule{0.2f, 0.2f, 0.21f, 1};
};

struct HelpSheet {
    std::string title, intro;
    bool banner = false;                    // the Nexus banner in place of the title (help.banner)
    float dim = 0.5f;                       // how dark the window goes behind the popup, the strip included (help.dim)
    std::vector<std::string> closeKeys;
    std::string closeText;
    std::string version;                    // the running version as the policy words it ("nexus v1.0.3";
                                            // help.version_format): one quiet line in the card's bottom right; empty, none
    std::vector<HelpSection> sections;
    std::vector<std::string> ungrouped;     // row ids no group names (shown in a last group of their section)
    std::vector<std::string> unlisted;      // chords bound but left off the sheet (help.unlisted: a key anyone would guess)
    HelpLayoutStyle layout;
    HelpColors colors;
};

// "oklch(L C H)", L from 0 to 1 (or a percentage), C from 0, H in degrees; or "#rrggbb". False when it is neither.
bool readHelpColor(std::string_view text, PrColor& out);

// The policy's answer to the help event (JSON), read into `sheet`: false, with the reason, when it is malformed. A
// colour or a number the policy leaves out keeps its default.
bool readHelpSheet(const std::string& json, HelpSheet& sheet, std::string& why);

// Asks `host` (the client policy, no bundle path: its applied rules) for the sheet (given this build's version,
// NEXUS_VERSION, to word as help.version_format says), its keys named as `platform`'s
// keyboard prints them: "macos" (also iPad) the Mac's symbols, "linux" and "windows" a PC keyboard's words
// ("Alt+Shift+/"; style.h kKeyboardPlatform, the window's own).
bool helpSheetOf(policy::Host& host, HelpSheet& sheet, std::string& why, const char* platform = style::kKeyboardPlatform);

// Every row of the sheet as one line, "<keys>  <text>  (<chords>)", under its section's and group's titles: what the tests and a
// log read.
std::string helpText(const HelpSheet& sheet);

// --- The layout ------------------------------------------------------------------------------------------------------

// The type sizes for a window, in px: the policy's sizes at the reference window times the window's scale (its width and
// height against the reference, the smaller, within min and max) and the text scale k.
struct HelpType {
    float scale = 1;            // the window's scale, before k
    float title = 0, intro = 0, section = 0, heading = 0, key = 0, text = 0;
    float em = 0;               // the row text's size: every other length is in these
    float line(float size, const HelpLayoutStyle& s) const { return size * s.lineHeight; }
};
HelpType helpType(const HelpLayoutStyle& style, PrVec2 extent, float k);

// What the layout needs measured, in px at the HelpType's sizes: each section's widest key cell (all a row's keys,
// drawn as pills with their gaps) and widest description, and the intro's width.
struct HelpMeasure {
    std::vector<float> keyWidth;     // by section: the key column, wide enough for nearly every row (a rare wider
                                     // row's keys wrap within it)
    std::vector<float> textWidth;    // by section
    // The same by section, by group: each group's own key column and widest description. A group lines its rows up
    // on its own key column, so one long key (/model <model> <effort>) widens only its group, not every column.
    std::vector<std::vector<float>> groupKeyWidth, groupTextWidth;
    PrVec2 banner{};                 // the banner image's size in texels: none (0) when it is off or did not open
};

// Where the banner goes (planHelp): over the sheet's top, in place of the title. It is the image scaled to the content's
// width, its ratio kept, no taller than bannerMaxHeight of the window. Narrow, it keeps bannerMinHeight and is cropped
// from the right rather than shrunk, as long as its word and bannerKeep past it fit. It is moved left by the word's
// inset, into the margin, so that the word stands on the sheet's left edge. Lengths in px; x from the sheet's left edge.
struct HelpBannerPlan {
    bool shown = false;
    float height = 0;                // the box's, and the image's
    float imageWidth = 0;            // the image as drawn (its ratio kept); wider than the box when it is cropped
    float left = 0;                  // the box's left (zero or less: it starts in the margin)
    float width = 0;                 // the box's
    float fadeLeft = 0, fadeRight = 0, fadeTop = 0, fadeBottom = 0;
    bool cropped() const { return imageWidth > width + 0.5f; }
};
HelpBannerPlan helpBanner(const HelpLayoutStyle& style, PrVec2 image, PrVec2 extent, float em, float contentWidth,
                          float sheetLeft);

// A section's key column from its rows' key cells: the widest, unless a few rows are much wider than the rest, when
// it is the widest of the rest (those rows' keys wrap onto a second line rather than push every description right).
float helpKeyColumn(std::vector<float> cells);

// Where everything goes: the column width and count, which columns each section takes, and which column each group
// stands in. Columns are as many as fit (measured: a column is the widest key, the gap, then the widest description),
// up to maxColumns: with two or more the sections stand side by side, each taking the columns that make the tallest
// column least; with one they stack. A section's groups keep their order, flowing down its columns.
struct HelpPlan {
    HelpType type;
    float margin = 0, columnGap = 0, keyGap = 0;
    std::vector<float> keyColumn;    // by section: the key cell's width; every description in it starts this far in
    std::vector<std::vector<float>> groupKeyColumn;  // by section, by group, when measured by group: in place of keyColumn
    float column = 0;                // a column's width
    int columns = 1;                 // across the sheet
    float left = 0;                  // the sheet's one left edge, in the window
    float width = 0;                 // from that edge to the last column's right
    bool stacked = false;            // the sections one under the other, in one column
    std::vector<int> sectionColumns; // by section: how many columns it takes
    std::vector<std::vector<int>> groupColumn;   // by section, by group: the column (within the section) it stands in
    float height = 0;                // the whole sheet's height, margins included, as planned (no row wraps)
    HelpBannerPlan banner;
};

// Rows of a group, its heading included, in px: the height it takes in a column.
float helpGroupHeight(const HelpGroup& group, const HelpPlan& plan, const HelpLayoutStyle& style);

HelpPlan planHelp(const HelpSheet& sheet, const HelpMeasure& measured, PrVec2 extent, float k);

} // namespace nexus
