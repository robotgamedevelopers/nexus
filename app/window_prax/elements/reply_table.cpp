// A Markdown table in a message (v1: src/view.cpp :3910-4250).
#include "reply_draw.h"

#include <utility>

namespace nexus::app::window_prax {

namespace {

// How many tables' columns are kept before they are forgotten and measured again.
constexpr std::size_t kKeptTables = 64;

// The header row is drawn heavier, each run keeping its own look: body text strong, code strong mono.
PrKitTextRole table_role(std::size_t row, PrKitTextRole role) {
    if (row != 0) return role;
    if (role == PrKitTextRole_Body) return PrKitTextRole_Strong;
    return role == PrKitTextRole_Mono ? static_cast<PrKitTextRole>(PrKitTextRole_MonoStrong) : role;
}

// Lets the text at `node` break a word only when the word alone is wider than its line, rather than at any character
// (the kit's wrap), which lets a table squeeze a column to a letter.
void break_only_long_words(Frame& f, PrLayoutNode node) {
    restyle_font(f, node, [](PrLayoutFontStyle& font) { font.overflowWrap = PrTextOverflowWrap_BreakWord; });
}

// Paints nothing of `node` and takes no pointer, while it keeps its place in the layout.
void unseen(Frame& f, PrLayoutNode node) {
    f.restyle_color(node, [](PrLayoutColorStyle& color) {
        color.visibility = PrLayoutVisibility_Hidden;
        color.pointerEvents = PrLayoutPointerEvents_None;
    });
}

template <typename Each>
void each_word(std::string_view text, const Each& each) {
    while (!text.empty()) {
        const auto space = text.find_first_of(" \n");
        each(text.substr(0, space));
        if (space == text.npos) return;
        text.remove_prefix(space + 1);
    }
}

}  // namespace

float ReplyDrawer::Draw::text_width(std::string_view text, PrKitTextRole role) {
    return std::ceil(d.shaped(f, text, f.kit->fonts[role]));
}

// The cells' text and roles and the room. The faces and sizes are the theme's, which clears what is kept as it changes.
std::string ReplyDrawer::Draw::table_key(const ChatParagraph& p) const {
    std::string key;
    const auto put = [&](const auto& value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); };
    put(room());
    put(look.table.padding_x);
    put(look.table.border_width);
    for (std::size_t r = 0; r < p.table_rows.size(); ++r) {
        put(p.table_rows[r].size());
        for (const auto& cell : p.table_rows[r]) {
            put(cell.runs.size());
            for (const auto& run : cell.runs) {
                put(table_role(r, run.role));
                put(run.text.size());
                key.append(run.text);
            }
        }
    }
    return key;
}

// Which columns wrap at spaces alone, so that no word breaks inside itself. Each column as wide as its longest word,
// padded and ruled, has to fit the room; while they do not, the column with the longest word lets its words break
// anywhere, until the rest fit.
std::vector<bool> ReplyDrawer::Draw::whole_words_of(const std::vector<float>& longest) const {
    const float edges = 2 * look.table.padding_x + look.table.border_width;
    const float letter = f.kit->theme.types[PrKitTextRole_Body].size;
    std::vector<bool> whole(longest.size(), true);
    float needed = look.table.border_width;
    for (const float w : longest) needed += w + edges;
    while (needed > room()) {
        std::size_t widest = longest.size();
        for (std::size_t c = 0; c < longest.size(); ++c) {
            if (whole[c] && (widest == longest.size() || longest[c] > longest[widest])) widest = c;
        }
        if (widest == longest.size()) break;
        whole[widest] = false;
        needed -= std::max(0.0f, longest[widest] - letter);
    }
    return whole;
}

std::vector<bool> ReplyDrawer::Draw::whole_words(const ChatParagraph& p) {
    std::string key = table_key(p);
    if (const auto found = d.whole_words_.find(key); found != d.whole_words_.end()) return found->second;
    const auto& rows = p.table_rows;
    std::vector<float> longest(rows.front().size(), 0.0f);
    for (std::size_t c = 0; c < longest.size(); ++c) {
        for (std::size_t r = 0; r < rows.size(); ++r) {
            if (c >= rows[r].size()) continue;
            for (const auto& run : rows[r][c].runs) {
                each_word(run.text, [&](std::string_view word) {
                    longest[c] = std::max(longest[c], text_width(word, table_role(r, run.role)));
                });
            }
        }
    }
    auto whole = whole_words_of(longest);
    if (d.whole_words_.size() >= kKeptTables) d.whole_words_.clear();
    d.whole_words_.emplace(std::move(key), whole);
    return whole;
}

// A long table's columns as each of its pieces sizes them: each column's widest cell and its longest word, so that two
// rows of no height holding them give every piece the columns the whole table takes. Found without measuring every cell,
// which would cost the frame that first shows the table what laying it out whole did: the few cells and words with the
// most bytes in each column are measured, and the widest taken.
const ReplyDrawer::TableSizing& ReplyDrawer::Draw::sizing(const ChatParagraph& p) {
    std::string key = table_key(p);
    if (const auto found = d.sizings_.find(key); found != d.sizings_.end()) return found->second;
    constexpr std::size_t kCandidates = 8;
    const auto& rows = p.table_rows;
    const std::size_t columns = rows.front().size();
    TableSizing made;
    made.widest.assign(columns, 0);
    made.longest.resize(columns);
    std::vector<float> longest(columns, 0.0f);
    for (std::size_t c = 0; c < columns; ++c) {
        std::vector<std::pair<std::size_t, std::uint32_t>> cells;   // bytes, row
        struct Word { std::size_t bytes; std::uint32_t row; PrKitTextRole role; std::string_view text; };
        std::vector<Word> words;
        const auto longer = [](const Word& a, const Word& b) { return a.bytes > b.bytes; };
        for (std::size_t r = 0; r < rows.size(); ++r) {
            if (c >= rows[r].size()) continue;
            const auto row = static_cast<std::uint32_t>(r);
            std::size_t bytes = 0;
            for (const auto& run : rows[r][c].runs) {
                bytes += run.text.size();
                each_word(run.text, [&](std::string_view word) {
                    if (!word.empty()) words.push_back(Word{word.size(), row, table_role(r, run.role), word});
                });
            }
            cells.emplace_back(bytes, row);
            if (words.size() > 4 * kCandidates) {
                std::partial_sort(words.begin(), words.begin() + kCandidates, words.end(), longer);
                words.resize(kCandidates);
            }
        }
        const auto most = std::min(kCandidates, cells.size());
        std::partial_sort(cells.begin(), cells.begin() + static_cast<std::ptrdiff_t>(most), cells.end(),
                          [](const auto& a, const auto& b) {
                              return a.first > b.first || (a.first == b.first && a.second < b.second);
                          });
        float widest = -1;
        for (std::size_t n = 0; n < most; ++n) {
            const auto r = cells[n].second;
            float width = 0;
            for (const auto& run : rows[r][c].runs) width += text_width(run.text, table_role(r, run.role));
            if (width > widest) {
                widest = width;
                made.widest[c] = r;
            }
        }
        const auto fewest = std::min(kCandidates, words.size());
        std::partial_sort(words.begin(), words.begin() + static_cast<std::ptrdiff_t>(fewest), words.end(), longer);
        for (std::size_t n = 0; n < fewest; ++n) {
            const float width = text_width(words[n].text, words[n].role);
            if (width > longest[c]) {
                longest[c] = width;
                made.longest[c] = TableSizing::Word{words[n].row, words[n].role, std::string(words[n].text)};
            }
        }
    }
    made.whole = whole_words_of(longest);
    if (d.sizings_.size() >= kKeptTables) d.sizings_.clear();
    return d.sizings_.emplace(std::move(key), std::move(made)).first->second;
}

// A table, or of a long one only its rows [from, to): those rows after two of no height that size its columns as the
// whole table's. Each row takes the height of its tallest cell, and its columns the width their content needs, so a
// short table stays short and a long one fills the message and wraps its cells' words, never past the edge.
PrLayoutNode ReplyDrawer::Draw::table(PrLayoutNode parent, const ChatParagraph& p, std::size_t from, std::size_t to) {
    const auto& rows = p.table_rows;
    if (rows.empty() || rows.front().empty()) return kPrLayoutNodeNone;
    const auto& t = look.table;
    to = std::min(to, rows.size());
    const TableSizing* sized = from > 0 || to < rows.size() ? &sizing(p) : nullptr;
    const auto whole = sized != nullptr ? sized->whole : whole_words(p);
    const std::size_t count = rows.front().size();

    auto table_style = prLayoutStyleDefault();
    auto box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Table;
    box.maxWidth = prLayoutLengthPercent(100);
    table_style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    auto flex = prLayoutFlexStyleDefault();
    flex.alignSelf = PrLayoutAlignment_Start;   // on the message's start edge, at its own width
    table_style.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
    auto tracks = prLayoutTableStyleDefault();
    tracks.tableLayout = PrLayoutTableLayout_Auto;
    table_style.groups[PrLayoutGroup_Table] = prLayoutTableStyleIntern(f.tree, &tracks);
    const auto table = prLayoutTreeFrameElement(f.tree, parent, 0, prLayoutStyleIntern(f.tree, &table_style));

    auto row_style = prLayoutStyleDefault();
    box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_TableRow;
    row_style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    const auto row_index = prLayoutStyleIntern(f.tree, &row_style);
    const auto rule = prLayoutUnitFromPx(t.border_width);
    const auto edge = prColor16FromColor(t.border);
    // A cell of row `r`; the two that size the columns have their side rules and padding alone.
    const auto cell_of = [&](PrLayoutNode row, std::size_t r, std::size_t c, bool sizer) {
        auto style = prLayoutStyleDefault();
        auto cell = prLayoutBoxStyleDefault();
        cell.display = PrLayoutDisplay_TableCell;
        const float y = sizer ? 0 : t.padding_y;
        set_padding(cell, y, t.padding_x, y, t.padding_x);
        auto decoration = prLayoutDecorationStyleDefault();
        if (!sizer && r == 0) decoration.background = prColor16FromColor(t.header_fill);
        for (int side = 0; side < PrRectSide_Count; ++side) {
            if (side == PrRectSide_Left && c != 0) continue;
            if (sizer ? side == PrRectSide_Top || side == PrRectSide_Bottom : side == PrRectSide_Top && r != 0) continue;
            cell.border[side] = rule;
            decoration.borderColor[side] = edge;
            decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
        }
        if (!sizer) {
            // Each corner cell rounds its own outer corner, its rules and its fill with it.
            const bool top = r == 0, bottom = r + 1 == rows.size(), first = c == 0, last = c + 1 == count;
            const bool round[4] = {top && first, top && last, bottom && last, bottom && first};
            for (std::size_t at = 0; at < 4; ++at) {
                if (round[at]) decoration.radii[2 * at] = decoration.radii[2 * at + 1] = px(t.radius);
            }
        }
        style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &cell);
        style.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &decoration);
        return prLayoutTreeFrameElement(f.tree, row, 0, prLayoutStyleIntern(f.tree, &style));
    };

    for (int which = 0; sized != nullptr && which < 2; ++which) {
        const auto row = prLayoutTreeFrameElement(f.tree, table, 0, row_index);
        sink.aside(row);
        for (std::size_t c = 0; c < count; ++c) {
            const auto text = span(cell_of(row, 0, c, true), PrKitTextRole_Body, PrKitWrap_Wrap);
            // No height, its overflow hidden and unseen: it sizes the column alone.
            f.restyle_box(text, [](PrLayoutBoxStyle& clip) {
                clip.height = px(0);
                clip.overflowX = clip.overflowY = PrLayoutOverflow_Hidden;
            });
            unseen(f, text);
            if (whole[c]) break_only_long_words(f, text);
            const auto words = [&](std::string_view content, PrKitTextRole role) {
                const auto node = span(text, role, PrKitWrap_Wrap);
                unseen(f, node);
                if (whole[c]) break_only_long_words(f, node);
                prLayoutTreeFrameText(f.tree, node, 0, view_of(content));
            };
            if (which == 0) {
                const auto r = sized->widest[c];
                if (c < rows[r].size()) {
                    for (const auto& run : rows[r][c].runs) words(run.text, table_role(r, run.role));
                }
            } else if (!sized->longest[c].text.empty()) {
                words(sized->longest[c].text, sized->longest[c].role);
            }
        }
    }

    for (std::size_t r = from; r < to; ++r) {
        const auto row = prLayoutTreeFrameElement(f.tree, table, 0, row_index);
        for (std::size_t c = 0; c < count; ++c) {
            const auto cell = cell_of(row, r, c, false);
            if (c >= rows[r].size()) continue;
            const auto& source = rows[r][c];
            auto body = text_style(PrKitTextRole_Body);
            body.align = source.align;
            body.wrap = PrKitWrap_Wrap;
            const auto text = prKitText(f.kit, cell, {}, body);
            if (whole[c]) break_only_long_words(f, text);
            std::string cell_text;
            for (const auto& run : source.runs) cell_text += run.text;
            sink.quote_as(text, std::move(cell_text));
            for (std::size_t n = 0; n < source.runs.size(); ++n) {
                const auto& run = source.runs[n];
                const auto node = span(text, table_role(r, run.role), PrKitWrap_Wrap);
                if (whole[c]) break_only_long_words(f, node);
                f.restyle(node, [](PrLayoutStyle& record) {
                    record.groups[PrLayoutGroup_Box] = prLayoutStyleDefault().groups[PrLayoutGroup_Box];
                });
                f.set_ink(node, source.highlight ? t.highlight_ink : run.href.empty() ? t.ink : t.link_ink.value_or(t.ink));
                if (source.highlight) {
                    // The words on a rounded chip, padded at its two ends.
                    f.restyle_decoration(node, [&](PrLayoutDecorationStyle& chip) {
                        chip.background = prColor16FromColor(t.highlight_fill);
                        set_radius(chip, t.highlight_radius);
                    });
                    f.restyle_box(node, [&](PrLayoutBoxStyle& chip) {
                        if (n == 0) chip.padding[PrRectSide_Left] = px(t.highlight_padding);
                        if (n + 1 == source.runs.size()) chip.padding[PrRectSide_Right] = px(t.highlight_padding);
                    });
                }
                const auto leaf = prLayoutTreeFrameText(f.tree, node, 0, view_of(run.text));
                if (!run.href.empty()) link(leaf, run.href);
            }
        }
    }
    return table;
}

}  // namespace nexus::app::window_prax
