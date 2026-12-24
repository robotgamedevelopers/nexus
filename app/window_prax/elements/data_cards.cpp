#include "data_cards.h"

#include "app/window/entry_lines.h"

#include "pr/kit_box.h"
#include "pr/layout_query.h"
#include "pr/layout_value.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

namespace {

constexpr std::string_view kUsageHead = "**Usage**\n";
constexpr std::string_view kSubscriptionHead = "**Subscription usage**";
constexpr std::string_view kInfoHead = "**Session info**";

using window::trimmed_line;

void margin_top(Frame& f, PrLayoutNode node, float top) {
    f.restyle_box(node, [&](PrLayoutBoxStyle& box) { box.margin[PrRectSide_Top] = prLayoutLengthPx(top); });
}

PrLayoutNode kit_column(Frame& f, PrLayoutNode parent, PrKitAlign align) {
    PrKitBoxStyle style{};
    style.align = align;
    return prKitBox(f.kit, parent, PrKitBox{}, style);
}

}  // namespace

bool CardLook::read(Reader& r, const JsonValue& node, const std::string& where) {
    *this = {};
    if (node.as_object() == nullptr) return r.fail(where + " is not an object");
    static const JsonValue kNone{};
    const auto part = [&](const char* name) -> const JsonValue& {
        const auto* found = Reader::field(node, name);
        return found != nullptr ? *found : kNone;
    };
    const auto length = [&](const JsonValue& from, const char* name, float& out, const std::string& at) {
        std::optional<float> v;
        if (!r.length(from, name, v, at)) return false;
        if (v) out = *v;
        return true;
    };
    const auto color = [&](const JsonValue& from, const char* name, PrColor& out, const std::string& at) {
        std::optional<PrColor> v;
        if (!r.color(from, name, v, at)) return false;
        if (v) out = *v;
        return true;
    };
    const JsonValue &u = part("usage"), &c = part("cost"), &i = part("info");
    const std::string at_u = where + ".usage", at_c = where + ".cost", at_i = where + ".info";
    if (!r.color(node, "fill", fill, where) || !length(node, "radius", radius, where) ||
        !length(node, "padding_x", padding_x, where) || !length(node, "padding_y", padding_y, where) ||
        !length(node, "gap", gap, where) || !color(node, "ink", ink, where) || !r.text(u, "title", usage.title, at_u) ||
        !r.text(u, "api_rate", usage.api_rate, at_u) || !length(u, "column_gap", usage.column_gap, at_u) ||
        !r.text(c, "title", cost.title, at_c) || !r.text(c, "by_model", cost.by_model, at_c) ||
        !r.text(c, "api_time", cost.api_time, at_c) || !r.text(c, "elapsed", cost.elapsed, at_c) ||
        !r.text(c, "code_changes", cost.code_changes, at_c) || !r.text(c, "price_gap", cost.price_gap, at_c) ||
        !r.text(c, "value_gap", cost.value_gap, at_c) || !color(i, "label_ink", info.label_ink, at_i) ||
        !length(i, "label_gap", info.label_gap, at_i) || !length(i, "row_gap", info.row_gap, at_i) ||
        !length(i, "title_gap", info.title_gap, at_i) || !length(i, "section_gap", info.section_gap, at_i)) {
        return false;
    }
    const auto* value = Reader::field(i, "value");
    return value == nullptr || info.value.read(r, *value, at_i + ".value");
}

void CardLook::dress(Frame& f, PrLayoutNode node) const {
    f.restyle_box(node, [&](PrLayoutBoxStyle& box) {
        box.padding[PrRectSide_Top] = box.padding[PrRectSide_Bottom] = prLayoutLengthPx(padding_y);
        box.padding[PrRectSide_Left] = box.padding[PrRectSide_Right] = prLayoutLengthPx(padding_x);
    });
    f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
        if (fill) decoration.background = prColor16FromColor(*fill);
        for (auto& corner : decoration.radii) corner = prLayoutLengthPx(radius);
    });
}

bool is_usage_notice(std::string_view source) {
    return source.starts_with(kUsageHead) || source.starts_with(kSubscriptionHead);
}

bool is_info_notice(std::string_view source) { return source.starts_with(kInfoHead); }

ChatMarkdown cost_report_blocks(std::string_view source, const CardLook::Cost& words) {
    ChatMarkdown blocks(1);
    blocks.back().runs.push_back({words.title, PrKitTextRole_Heading, {}});
    bool models = false, fresh = true;
    while (!source.empty()) {
        const auto end = source.find('\n');
        const auto line = trimmed_line(source.substr(0, end));
        source = end == source.npos ? std::string_view{} : source.substr(end + 1);
        if (line.empty()) continue;
        if (line == "Usage by model:") {
            blocks.emplace_back().runs.push_back({words.by_model, PrKitTextRole_Strong, {}});
            models = fresh = true;
            continue;
        }
        const auto colon = line.find(':');
        std::string name(trimmed_line(line.substr(0, colon)));
        auto value = colon == line.npos ? line : trimmed_line(line.substr(colon + 1));
        const bool cache = name.starts_with("Prompt cache");
        if (cache) {
            models = false;
            fresh = true;
        }
        if (models || fresh) blocks.emplace_back();
        auto& runs = blocks.back().runs;
        if (!runs.empty()) runs.push_back({"\n", PrKitTextRole_Body, {}});
        if (colon != line.npos) {
            if (name == "Total duration (API)") name = words.api_time;
            else if (name == "Total duration (wall)") name = words.elapsed;
            else if (name == "Total code changes") name = words.code_changes;
            runs.push_back({name, PrKitTextRole_Strong, {}});
            if (models && value.ends_with(')')) {
                if (const auto price = value.rfind(" ($"); price != value.npos) {
                    runs.push_back({words.price_gap + std::string(value.substr(price + 2, value.size() - price - 3)),
                                    PrKitTextRole_Body, {}});
                    value = value.substr(0, price);
                }
            }
            runs.push_back({models || cache ? "\n" : words.value_gap, PrKitTextRole_Body, {}});
        }
        if (!value.empty()) {
            const auto role = static_cast<PrKitTextRole>(models || cache ? PrKitTextRole_BodySmall : PrKitTextRole_Body);
            runs.push_back({std::string(value), role, {}});
        }
        fresh = false;
    }
    return blocks;
}

bool draw_usage_grid(Frame& f, PrLayoutNode bubble, std::string_view source, const CardLook& look, ReplySink& sink) {
    if (!source.starts_with(kUsageHead)) return false;
    std::vector<std::pair<std::string_view, std::string_view>> rows;
    std::vector<std::string_view> footers;
    auto remaining = source.substr(kUsageHead.size());
    bool none_left = false;
    // A server's rows read "Usage x% used", and the card is those rows alone; one from before that sends "% left" rows,
    // under the title.
    bool locked = false;
    while (!remaining.empty()) {
        const auto newline = remaining.find('\n');
        const auto line = remaining.substr(0, newline);
        const bool used = line.ends_with("% used");
        const bool quota = used || line.ends_with("% left") || line.ends_with(" unavailable");
        locked = locked || used;
        if (footers.empty() && quota) {
            const auto suffix = line.ends_with("% left") || used ? line.size() - 6 : line.size();
            const auto gap = line.substr(0, suffix).rfind(' ');
            if (gap == line.npos) return false;
            rows.emplace_back(line.substr(0, gap), line.substr(gap + 1));
            none_left = none_left || line.ends_with(" 0% left");
        } else if (!rows.empty() && !line.empty()) {
            if (line != "Credits available") {
                footers.push_back(line == "Using API Rate" ? std::string_view(look.usage.api_rate) : line);
            } else if (none_left) {
                footers.push_back(look.usage.api_rate);
            }
        } else {
            return false;
        }
        if (newline == remaining.npos) break;
        remaining.remove_prefix(newline + 1);
    }
    if (rows.empty()) return false;
    const auto selected = [&](PrLayoutNode node) { sink.paragraph(node, std::nullopt); };
    if (!locked) selected(declare_line(f, bubble, look.usage.title, PrKitTextRole_Strong, look.ink));
    PrKitBoxStyle grid{};
    grid.direction = PrKitDirection_Row;
    grid.gap = look.usage.column_gap;
    const auto columns = prKitBox(f.kit, bubble, PrKitBox{}, grid);
    const auto names = kit_column(f, columns, PrKitAlign_Start);
    const auto balances = kit_column(f, columns, PrKitAlign_End);
    for (const auto& [name, balance] : rows) {
        (void)declare_line(f, names, name, PrKitTextRole_Body, look.ink);
        (void)declare_line(f, balances, balance, PrKitTextRole_Body, look.ink);
    }
    for (const auto footer : footers) selected(declare_line(f, bubble, footer, PrKitTextRole_Body, look.ink));
    return true;
}

bool draw_session_info(Frame& f, PrLayoutNode bubble, std::string_view source, const CardLook& look, ReplyDrawer& drawer,
                       float column_width, ReplySink& sink) {
    if (!is_info_notice(source)) return false;
    const auto sections = chat_session_info(source);
    if (sections.empty()) return false;
    const auto& info = look.info;
    const auto card = kit_column(f, bubble, PrKitAlign_Start);
    const auto value = [&](PrLayoutNode cell, const std::string& text) {
        ReplyMessage message;
        message.source = text;
        message.column_width = column_width;
        drawer.draw(f, cell, info.value, message, &sink);
    };
    for (std::size_t s = 0; s < sections.size(); ++s) {
        const auto& section = sections[s];
        const auto title = declare_line(f, card, section.title, PrKitTextRole_Strong, look.ink);
        sink.paragraph(title, std::nullopt);
        if (s != 0) margin_top(f, title, info.section_gap);
        const bool labelled = std::any_of(section.rows.begin(), section.rows.end(),
                                          [](const ChatInfoRow& row) { return !row.label.empty(); });
        if (!labelled) {
            for (std::size_t r = 0; r < section.rows.size(); ++r) {
                const auto cell = kit_column(f, card, PrKitAlign_Start);
                margin_top(f, cell, r != 0 ? info.row_gap : info.title_gap);
                value(cell, section.rows[r].value);
            }
            continue;
        }
        const auto plain = [&](PrLayoutBoxStyle box, const PrLayoutFlexStyle* flex, const PrLayoutTableStyle* tracks) {
            auto record = prLayoutStyleDefault();
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
            if (flex != nullptr) record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, flex);
            if (tracks != nullptr) record.groups[PrLayoutGroup_Table] = prLayoutTableStyleIntern(f.tree, tracks);
            return prLayoutStyleIntern(f.tree, &record);
        };
        auto box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Table;
        box.margin[PrRectSide_Top] = prLayoutLengthPx(info.title_gap);
        auto flex = prLayoutFlexStyleDefault();
        flex.alignSelf = PrLayoutAlignment_Start;
        auto tracks = prLayoutTableStyleDefault();
        tracks.tableLayout = PrLayoutTableLayout_Auto;
        const auto table = prLayoutTreeFrameElement(f.tree, card, 0, plain(box, &flex, &tracks));
        box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_TableRow;
        const auto row_style = plain(box, nullptr, nullptr);
        for (std::size_t r = 0; r < section.rows.size(); ++r) {
            const auto row = prLayoutTreeFrameElement(f.tree, table, 0, row_style);
            const auto cell = [&](bool name) {
                auto style = prLayoutBoxStyleDefault();
                style.display = PrLayoutDisplay_TableCell;
                style.padding[PrRectSide_Top] = prLayoutLengthPx(r != 0 ? info.row_gap : 0);
                style.padding[PrRectSide_Right] = prLayoutLengthPx(name ? info.label_gap : 0);
                return prLayoutTreeFrameElement(f.tree, row, 0, plain(style, nullptr, nullptr));
            };
            (void)declare_line(f, cell(true), section.rows[r].label, PrKitTextRole_Body, info.label_ink);
            value(cell(false), section.rows[r].value);
        }
    }
    return true;
}

}  // namespace nexus::app::window_prax
