#include "help_sheet.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <memory>

#include "policy/host.h"
#include "pr/color_space.h"
#include "pr/json.h"

namespace nexus {
namespace {

#ifdef NEXUS_VERSION
constexpr const char* kVersion = NEXUS_VERSION;     // CMake's PROJECT_VERSION ("1.0.3")
#else
constexpr const char* kVersion = "";
#endif

using Index = PrJsonValueIndex;

std::string_view stringAt(const PrJson* d, Index i) {
    const auto s = prJsonString(d, i);
    return s.data ? std::string_view(s.data, s.size) : std::string_view();
}

Index member(const PrJson* d, Index obj, std::string_view name) {
    return prJsonMember(d, obj, PrStringView{name.data(), name.size()});
}

bool readString(const PrJson* d, Index obj, std::string_view name, std::string& out) {
    const auto at = member(d, obj, name);
    if (at == kPrJsonMissing) return true;
    if (prJsonKind(d, at) != PrJsonKind_String) return false;
    out = stringAt(d, at);
    return true;
}

bool readStrings(const PrJson* d, Index at, std::vector<std::string>& out) {
    if (at == kPrJsonMissing) return true;
    if (prJsonKind(d, at) != PrJsonKind_Array) return false;
    out.clear();
    for (uint32_t i = 0; i < prJsonCount(d, at); ++i) {
        const auto e = prJsonElement(d, at, i);
        if (prJsonKind(d, e) != PrJsonKind_String) return false;
        out.emplace_back(stringAt(d, e));
    }
    return true;
}

// A number the policy may leave out (it keeps the default), within [min, max].
bool readNumber(const PrJson* d, Index obj, std::string_view name, float& out, double min, double max,
                std::string& why) {
    const auto at = member(d, obj, name);
    if (at == kPrJsonMissing) return true;
    const double v = prJsonNumber(d, at, std::numeric_limits<double>::quiet_NaN());
    if (prJsonKind(d, at) != PrJsonKind_Number || !std::isfinite(v) || v < min || v > max) {
        why = "help.layout." + std::string(name) + " must be a number from " + std::to_string(min) + " to " +
              std::to_string(max);
        return false;
    }
    out = float(v);
    return true;
}

bool readRow(const PrJson* d, Index at, HelpRow& row) {
    if (prJsonKind(d, at) != PrJsonKind_Object) return false;
    return readString(d, at, "id", row.id) && readStrings(d, member(d, at, "keys"), row.keys) &&
           readStrings(d, member(d, at, "chords"), row.chords) && readString(d, at, "text", row.text);
}

float parsed(std::string_view word, bool& ok) {
    bool percent = false;
    if (!word.empty() && word.back() == '%') {
        percent = true;
        word.remove_suffix(1);
    }
    float v = 0;
    const auto r = std::from_chars(word.data(), word.data() + word.size(), v);
    ok = ok && r.ec == std::errc{} && r.ptr == word.data() + word.size() && std::isfinite(v);
    return percent ? v / 100 : v;
}

} // namespace

bool readHelpColor(std::string_view text, PrColor& out) {
    if (text.size() == 7 && text.front() == '#') {
        unsigned v = 0;
        const auto r = std::from_chars(text.data() + 1, text.data() + 7, v, 16);
        if (r.ec != std::errc{} || r.ptr != text.data() + 7) return false;
        out = PrColor{float((v >> 16) & 255) / 255, float((v >> 8) & 255) / 255, float(v & 255) / 255, 1};
        return true;
    }
    constexpr std::string_view open = "oklch(";
    if (!text.starts_with(open) || !text.ends_with(")")) return false;
    text = text.substr(open.size(), text.size() - open.size() - 1);
    std::vector<std::string_view> words;
    while (!text.empty()) {
        const auto start = text.find_first_not_of(' ');
        if (start == text.npos) break;
        text.remove_prefix(start);
        const auto end = text.find(' ');
        words.push_back(text.substr(0, end));
        text.remove_prefix(end == text.npos ? text.size() : end);
    }
    if (words.size() != 3) return false;
    bool ok = true;
    const double in[3] = {parsed(words[0], ok), parsed(words[1], ok), parsed(words[2], ok)};
    if (!ok || in[0] < 0 || in[0] > 1 || in[1] < 0 || in[1] > 0.5) return false;
    double rgb[3] = {};
    prColorConvert(PrColorSpace_Oklch, PrColorSpace_Srgb, in, rgb);
    const auto channel = [](double v) { return float(std::clamp(v, 0.0, 1.0)); };
    out = PrColor{channel(rgb[0]), channel(rgb[1]), channel(rgb[2]), 1};
    return true;
}

bool readHelpSheet(const std::string& json, HelpSheet& sheet, std::string& why) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    const PrJson* d = doc.get();
    if (!prJsonParse(doc.get(), {json.data(), json.size()}, nullptr) || prJsonKind(d, 0) != PrJsonKind_Object) {
        why = "the help event must answer an object (policy/rules/client/window.star _help_sheet)";
        return false;
    }
    HelpSheet out;
    if (!readString(d, 0, "title", out.title) || !readString(d, 0, "intro", out.intro) ||
            !readString(d, 0, "version", out.version)) {
        why = "help: title, intro and version are strings";
        return false;
    }
    if (const auto close = member(d, 0, "close"); close != kPrJsonMissing) {
        if (!readStrings(d, member(d, close, "keys"), out.closeKeys) || !readString(d, close, "text", out.closeText)) {
            why = "help: close is {\"keys\": [...], \"text\": \"...\"}";
            return false;
        }
    }
    const auto sections = member(d, 0, "sections");
    if (prJsonKind(d, sections) != PrJsonKind_Array) {
        why = "help: sections must be a list";
        return false;
    }
    for (uint32_t s = 0; s < prJsonCount(d, sections); ++s) {
        const auto at = prJsonElement(d, sections, s);
        HelpSection section;
        const auto groups = member(d, at, "groups");
        if (prJsonKind(d, at) != PrJsonKind_Object || !readString(d, at, "id", section.id) ||
                !readString(d, at, "title", section.title) || prJsonKind(d, groups) != PrJsonKind_Array) {
            why = "help: each section is {\"id\", \"title\", \"groups\": [...]}";
            return false;
        }
        for (uint32_t g = 0; g < prJsonCount(d, groups); ++g) {
            const auto ga = prJsonElement(d, groups, g);
            HelpGroup group;
            const auto rows = member(d, ga, "rows");
            if (prJsonKind(d, ga) != PrJsonKind_Object || !readString(d, ga, "title", group.title) ||
                    prJsonKind(d, rows) != PrJsonKind_Array) {
                why = "help: each group is {\"title\", \"rows\": [...]}";
                return false;
            }
            for (uint32_t r = 0; r < prJsonCount(d, rows); ++r) {
                HelpRow row;
                if (!readRow(d, prJsonElement(d, rows, r), row)) {
                    why = "help: each row is {\"id\", \"keys\": [...], \"chords\": [...], \"text\"}";
                    return false;
                }
                group.rows.push_back(std::move(row));
            }
            section.groups.push_back(std::move(group));
        }
        out.sections.push_back(std::move(section));
    }
    if (const auto b = member(d, 0, "banner"); b != kPrJsonMissing) {
        const auto kind = prJsonKind(d, b);
        if (kind != PrJsonKind_True && kind != PrJsonKind_False) {
            why = "help.banner is true or false";
            return false;
        }
        out.banner = kind == PrJsonKind_True;
    }
    if (const auto at = member(d, 0, "dim"); at != kPrJsonMissing) {
        const double v = prJsonNumber(d, at, std::numeric_limits<double>::quiet_NaN());
        if (prJsonKind(d, at) != PrJsonKind_Number || !std::isfinite(v) || v < 0 || v > 1) {
            why = "help.dim must be a number from 0 to 1";
            return false;
        }
        out.dim = float(v);
    }
    if (!readStrings(d, member(d, 0, "ungrouped"), out.ungrouped)) {
        why = "help: ungrouped is a list of row ids";
        return false;
    }
    if (!readStrings(d, member(d, 0, "unlisted"), out.unlisted)) {
        why = "help: unlisted is a list of chords";
        return false;
    }
    if (const auto l = member(d, 0, "layout"); l != kPrJsonMissing) {
        auto& s = out.layout;
        const struct { const char* name; float* value; double min, max; } numbers[] = {
            {"reference_width", &s.referenceWidth, 200, 20000}, {"reference_height", &s.referenceHeight, 200, 20000},
            {"min_scale", &s.minScale, 0.25, 4}, {"max_scale", &s.maxScale, 0.25, 4},
            {"title_size", &s.titleSize, 4, 400}, {"intro_size", &s.introSize, 4, 400},
            {"section_size", &s.sectionSize, 4, 400}, {"heading_size", &s.headingSize, 4, 400},
            {"key_size", &s.keySize, 4, 400}, {"text_size", &s.textSize, 4, 400},
            {"title_weight", &s.titleWeight, 100, 1000}, {"section_weight", &s.sectionWeight, 100, 1000},
            {"heading_weight", &s.headingWeight, 100, 1000}, {"key_weight", &s.keyWeight, 100, 1000},
            {"text_weight", &s.textWeight, 100, 1000}, {"line_height", &s.lineHeight, 1, 3},
            {"row_gap", &s.rowGap, 0, 10}, {"heading_gap", &s.headingGap, 0, 10}, {"group_gap", &s.groupGap, 0, 20},
            {"section_gap", &s.sectionGap, 0, 20}, {"intro_gap", &s.introGap, 0, 20}, {"margin", &s.margin, 0, 20},
            {"column_gap", &s.columnGap, 0, 20}, {"key_gap", &s.keyGap, 0, 20}, {"max_columns", &s.maxColumns, 1, 8},
            {"pill_padding_x", &s.pillPaddingX, 0, 4}, {"pill_padding_y", &s.pillPaddingY, 0, 4},
            {"pill_radius", &s.pillRadius, 0, 4}, {"pill_gap", &s.pillGap, 0, 4},
            {"banner_max_height", &s.bannerMaxHeight, 0.02, 0.6}, {"banner_min_height", &s.bannerMinHeight, 0, 40},
            {"banner_word_left", &s.bannerWordLeft, 0, 0.9}, {"banner_word_right", &s.bannerWordRight, 0.01, 1},
            {"banner_keep", &s.bannerKeep, 0, 1}, {"banner_fade_left", &s.bannerFadeLeft, 0, 0.5},
            {"banner_fade_right", &s.bannerFadeRight, 0, 0.5}, {"banner_fade_top", &s.bannerFadeTop, 0, 0.5},
            {"banner_fade_bottom", &s.bannerFadeBottom, 0, 0.9}, {"banner_gap", &s.bannerGap, 0, 10},
        };
        for (const auto& n : numbers)
            if (!readNumber(d, l, n.name, *n.value, n.min, n.max, why)) return false;
        if (s.minScale > s.maxScale) {
            why = "help.layout.min_scale must not be above max_scale";
            return false;
        }
        if (s.bannerWordLeft >= s.bannerWordRight) {
            why = "help.layout.banner_word_left must be left of banner_word_right";
            return false;
        }
    }
    if (const auto c = member(d, 0, "colors"); c != kPrJsonMissing) {
        auto& k = out.colors;
        const struct { const char* name; PrColor* value; } colors[] = {
            {"background", &k.background}, {"title", &k.title}, {"intro", &k.intro}, {"section", &k.section},
            {"heading", &k.heading}, {"key", &k.key}, {"key_fill", &k.keyFill}, {"text", &k.text}, {"rule", &k.rule},
        };
        for (const auto& color : colors) {
            const auto at = member(d, c, color.name);
            if (at == kPrJsonMissing) continue;
            if (!readHelpColor(stringAt(d, at), *color.value)) {
                why = std::string("help.colors.") + color.name + " must be \"oklch(L C H)\" or \"#rrggbb\"";
                return false;
            }
        }
    }
    sheet = std::move(out);
    return true;
}

bool helpSheetOf(policy::Host& host, HelpSheet& sheet, std::string& why, const char* platform) {
    const auto answer = host.decide({}, "app.help",
        std::string(R"({"platform":")") + platform + R"(","version":")" + kVersion + R"("})", why);
    if (!why.empty()) return false;
    return readHelpSheet(answer, sheet, why);
}

std::string helpText(const HelpSheet& sheet) {
    std::string out = sheet.title + "\n" + sheet.intro + "\n";
    for (const auto& section : sheet.sections) {
        out += "\n# " + section.title + "\n";
        for (const auto& group : section.groups) {
            out += "## " + group.title + "\n";
            for (const auto& row : group.rows) {
                std::string keys;
                for (const auto& key : row.keys) keys += (keys.empty() ? "" : " ") + key;
                std::string chords;
                for (const auto& chord : row.chords) chords += (chords.empty() ? "" : ", ") + chord;
                out += keys + "  " + row.text + (chords.empty() ? "" : "  (" + chords + ")") + "\n";
            }
        }
    }
    return out;
}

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

HelpBannerPlan helpBanner(const HelpLayoutStyle& s, PrVec2 image, PrVec2 extent, float em, float contentWidth,
                          float sheetLeft) {
    HelpBannerPlan b;
    if (image.x < 1 || image.y < 1 || contentWidth < 1) return b;
    const float ratio = image.x / image.y;
    const float cap = std::max(1.0f, s.bannerMaxHeight * extent.y);
    const float least = std::min(cap, s.bannerMinHeight * em);
    // The word stands on the sheet's edge: the image starts its inset before it, in the margin as far as there is one.
    const float inset = s.bannerWordLeft;
    float h = std::min(cap, contentWidth / ((1 - inset) * ratio));     // the whole image, scaled to the content
    h = std::max(h, least);                                            // or cropped, before the word shrinks
    const float word = std::min(1.0f, s.bannerWordRight + s.bannerKeep) - inset;
    if (word * h * ratio > contentWidth) h = contentWidth / (word * ratio);   // the word and what follows it must fit
    b.shown = h >= 1;
    if (!b.shown) return b;
    b.height = std::floor(h);
    b.imageWidth = b.height * ratio;
    const float shift = std::min(inset * b.imageWidth, std::max(0.0f, sheetLeft));
    b.left = -std::floor(shift);
    b.width = std::min(b.imageWidth, contentWidth - b.left);
    // The fades: never into the word.
    b.fadeLeft = std::min(s.bannerFadeLeft * b.imageWidth, 0.8f * inset * b.imageWidth);
    const float past = b.width - (s.bannerWordRight - inset) * b.imageWidth - shift;    // room right of the word
    b.fadeRight = std::clamp(s.bannerFadeRight * b.imageWidth, 0.0f, std::max(0.0f, past));
    b.fadeTop = s.bannerFadeTop * b.height;
    b.fadeBottom = s.bannerFadeBottom * b.height;
    return b;
}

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
    // The banner's place is the content's width, which the columns give: planned below, with its height here.
    const float content = [&] {
        const int c = (plan.columns < 2 || int(sections) > plan.columns || sections == 0) ? 1 : plan.columns;
        const float column = c == 1 ? std::min(plan.column, room) : plan.column;
        return float(c) * column + float(c - 1) * plan.columnGap;
    }();
    const float sheetLeft = std::max(plan.margin, std::floor((extent.x - content) / 2));
    if (sheet.banner) plan.banner = helpBanner(s, measured.banner, extent, em, content, sheetLeft);
    const float top = plan.banner.shown ? plan.banner.height + s.bannerGap * em : t.line(t.title, s);
    const float header = top + t.line(t.intro, s) + s.introGap * em;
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

} // namespace nexus
