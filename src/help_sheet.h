// The help sheet (/help; no key opens it): a popup card over the darkened window (it began as a full-window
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

#include "nexus_ui_fallbacks.h"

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
    float referenceWidth = ui_default::help_layout::reference_width;
    float referenceHeight = ui_default::help_layout::reference_height;
    float minScale = ui_default::help_layout::min_scale;
    float maxScale = ui_default::help_layout::max_scale;
    float titleSize = ui_default::help_layout::title_size;
    float introSize = ui_default::help_layout::intro_size;
    float sectionSize = ui_default::help_layout::section_size;
    float headingSize = ui_default::help_layout::heading_size;
    float keySize = ui_default::help_layout::key_size;
    float textSize = ui_default::help_layout::text_size;
    float titleWeight = ui_default::help_layout::title_weight;
    float sectionWeight = ui_default::help_layout::section_weight;
    float headingWeight = ui_default::help_layout::heading_weight;
    float keyWeight = ui_default::help_layout::key_weight;
    float textWeight = ui_default::help_layout::text_weight;
    float lineHeight = ui_default::help_layout::line_height;
    float rowGap = ui_default::help_layout::row_gap;
    float headingGap = ui_default::help_layout::heading_gap;
    float groupGap = ui_default::help_layout::group_gap;
    float sectionGap = ui_default::help_layout::section_gap;
    float introGap = ui_default::help_layout::intro_gap;
    float margin = ui_default::help_layout::margin;
    float columnGap = ui_default::help_layout::column_gap;
    float keyGap = ui_default::help_layout::key_gap;
    float maxColumns = ui_default::help_layout::max_columns;
    float pillPaddingX = ui_default::help_layout::pill_padding_x;
    float pillPaddingY = ui_default::help_layout::pill_padding_y;
    float pillRadius = ui_default::help_layout::pill_radius;
    float pillGap = ui_default::help_layout::pill_gap;
    // The banner (helpBanner): its height at most a share of the window's, and at least this many ems while there is
    // room; where its word starts and ends across the image, and how much of the image past the word a crop keeps (shares
    // of its width); its fades into the sheet at each edge (shares of the drawn image's width or height); its gap above
    // the intro (ems).
    float bannerMaxHeight = ui_default::help_layout::banner_max_height;
    float bannerMinHeight = ui_default::help_layout::banner_min_height;
    float bannerWordLeft = ui_default::help_layout::banner_word_left;
    float bannerWordRight = ui_default::help_layout::banner_word_right;
    float bannerKeep = ui_default::help_layout::banner_keep;
    float bannerFadeLeft = ui_default::help_layout::banner_fade_left;
    float bannerFadeRight = ui_default::help_layout::banner_fade_right;
    float bannerFadeTop = ui_default::help_layout::banner_fade_top;
    float bannerFadeBottom = ui_default::help_layout::banner_fade_bottom;
    float bannerGap = ui_default::help_layout::banner_gap;
    bool operator==(const HelpLayoutStyle&) const = default;
};

struct HelpColors {
    PrColor background = ui_default::help_colors::background<PrColor>();
    PrColor title = ui_default::help_colors::title<PrColor>();
    PrColor intro = ui_default::help_colors::intro<PrColor>();
    PrColor section = ui_default::help_colors::section<PrColor>();
    PrColor heading = ui_default::help_colors::heading<PrColor>();
    PrColor key = ui_default::help_colors::key<PrColor>();
    PrColor keyFill = ui_default::help_colors::key_fill<PrColor>();
    PrColor text = ui_default::help_colors::text<PrColor>();
    PrColor rule = ui_default::help_colors::rule<PrColor>();
};

struct HelpSheet {
    std::string title, intro;
    bool banner = ui_default::help_sheet::banner;                    // the Nexus banner in place of the title (help.banner)
    float dim = ui_default::help_sheet::dim;                       // how dark the window goes behind the popup, the strip included (help.dim)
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
