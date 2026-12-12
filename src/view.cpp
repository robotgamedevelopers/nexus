#include <sstream>
#include "pr/hash.h"
#include "view.h"
#include "sync/merge.h"

#include <algorithm>
#include <charconv>
#include <condition_variable>
#include <thread>
#include <mutex>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "pr/color_space.h"
#include "pr/draw_list.h"
#include "pr/json.h"
#include "pr/kit_choice.h"
#include "pr/kit_box.h"
#include "pr/kit_button.h"
#include "pr/kit_icon.h"
#include "pr/kit_image.h"
#include "pr/image_select.h"
#include "pr/image_texture_source.h"
#include "pr/compress_select.h"
#include "pr/kit_input.h"
#include "pr/kit_menu.h"
#include "pr/font.h"
#include "pr/kit_text.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/text_layout.h"
#include "pr/text_shaping.h"
#include "pr/text.h"
#include "pr/ui_records.h"
#include "pr/ui_text_edit.h"
#include "pr/unicode_grapheme.h"

#include "bus_line.h"
#include "joined_shape.h"
#include "pending_dash.h"
#include "peer_talk.h"
#include "credits_bubble.h"
#include "scanner_glow.h"
#include "style.h"
#include "reply_orphan.h"
#include "touch_keys.h"

namespace nexus {

namespace {

using namespace style;

std::string_view trimUsageLine(std::string_view line) {
    const auto start = line.find_first_not_of(" \t\r\n");
    return start == line.npos ? std::string_view{} : line.substr(start, line.find_last_not_of(" \t\r\n") - start + 1);
}

bool answersUsage(const Tab& tab, size_t entry) {
    if (entry > tab.transcript.size()) return false;
    while (entry && tab.transcript[entry - 1].kind == EntryKind::Tool) --entry;
    return entry && tab.transcript[entry - 1].kind == EntryKind::Person &&
        trimUsageLine(tab.transcript[entry - 1].text) == "/usage";
}

// Older harness transcripts store the command result as plain, aligned terminal output.
bool isCostReport(std::string_view source) {
    return trimUsageLine(source).starts_with("Total cost:") && source.find("Total duration (API):") != source.npos;
}

ChatMarkdown costReportBlocks(std::string_view source) {
    ChatMarkdown blocks(1);
    blocks.back().runs.push_back({"Session usage", PrKitTextRole_Heading, {}});
    bool models = false;
    bool newGroup = true;
    while (!source.empty()) {
        const auto end = source.find('\n');
        const auto line = trimUsageLine(source.substr(0, end));
        source = end == source.npos ? std::string_view{} : source.substr(end + 1);
        if (line.empty()) continue;
        if (line == "Usage by model:") {
            blocks.emplace_back().runs.push_back({"Usage by model", PrKitTextRole_Strong, {}});
            models = newGroup = true;
            continue;
        }
        const auto colon = line.find(':');
        auto name = trimUsageLine(line.substr(0, colon));
        auto value = colon == line.npos ? line : trimUsageLine(line.substr(colon + 1));
        if (name.starts_with("Prompt cache")) {
            models = false;
            newGroup = true;
        }
        if (models || newGroup) blocks.emplace_back();
        auto& runs = blocks.back().runs;
        if (!runs.empty()) runs.push_back({"\n", PrKitTextRole_Body, {}});
        if (colon != line.npos) {
            if (name == "Total duration (API)") name = "API time";
            if (name == "Total duration (wall)") name = "Elapsed time";
            if (name == "Total code changes") name = "Code changes";
            runs.push_back({std::string(name), PrKitTextRole_Strong, {}});
            if (models && value.ends_with(')')) {
                const auto price = value.rfind(" ($");
                if (price != value.npos) {
                    runs.push_back({"  ·  " + std::string(value.substr(price + 2, value.size() - price - 3)), PrKitTextRole_Body, {}});
                    value = value.substr(0, price);
                }
            }
            runs.push_back({models || name.starts_with("Prompt cache") ? "\n" : "   ", PrKitTextRole_Body, {}});
        }
        if (!value.empty()) {
            const auto role = models || name.starts_with("Prompt cache") ? PrKitTextRole_BodySmall : PrKitTextRole_Body;
            runs.push_back({std::string(value), static_cast<PrKitTextRole>(role), {}});
        }
        newGroup = false;
    }
    return blocks;
}

std::string_view lastPathComponent(std::string_view path) {
    auto end = path.find_last_not_of("/\\");
    if (end == path.npos || path.empty() || path.front() == '{' || path.front() == '[') return {};
    path = path.substr(0, end + 1);
    return path.substr(path.find_last_of("/\\") + 1);
}

// Read the filename from a simple tail command for display. Never interpret or run the command.
std::string tailFilename(std::string_view command) {
    if (!command.starts_with("tail ")) return {};
    std::string word, file;
    char quote = 0;
    bool skipCount = false;
    for (std::size_t i = 5; i <= command.size(); ++i) {
        const char c = i < command.size() ? command[i] : ' ';
        if (quote && c == quote) { quote = 0; continue; }
        if (!quote && (c == '\'' || c == '"')) { quote = c; continue; }
        if (c == '\\' && quote != '\'' && i + 1 < command.size()) { word += command[++i]; continue; }
        const bool stop = !quote && (c == '|' || c == ';' || c == '&');
        if (quote || (!stop && c != ' ' && c != '\t')) { word += c; continue; }
        if (!word.empty()) {
            if (skipCount) skipCount = false;
            else if (word == "-n" || word == "-c") skipCount = true;
            else if (word[0] != '-') {
                if (!file.empty()) return {};
                file = lastPathComponent(word);
            }
            word.clear();
        }
        if (stop) break;
    }
    return quote ? std::string{} : file;
}

std::string compactToolLabel(std::string_view format, std::string_view detail) {
    const auto start = format.find('{');
    if (start == format.npos) return std::string(format);
    const auto field = format.substr(start);
    std::string value;
    if (field == "{filename}") value = lastPathComponent(detail);
    else if (field == "{tail_file}") value = tailFilename(detail);
    else if (field == "{selection}" && detail.starts_with("select:")) value = detail.substr(7);
    auto label = std::string(format.substr(0, start));
    if (value.empty() && label.ends_with(' ')) label.pop_back();
    return label + value;
}

// Dedicated theme slots for independently configurable app text. Each uses the kit's UI font.
constexpr PrKitTextRole kSelectedTabRole = PrKitTextRole_MonoStrong;
constexpr PrKitTextRole kTabRole = PrKitTextRole_MonoNum;
constexpr PrKitTextRole kAccountRole = PrKitTextRole_Caption;
// The text of a menu item in the kit's dialogs (the signed-in accounts dialog's and the /account card's rows), and the
// room kept either side of a dialog whose rows are cut to fit (accountDialog).
constexpr PrKitTextRole kDialogRowRole = PrKitTextRole_Body;

// The AI's text an item of the transcript draws as one (TranscriptItems): the text of its first entry `entry`, then of
// each AI entry after it among its `count`, each of which goes on the block before it (Entry::continues: the server cut
// the block where a message was taken into the turn, or at the entry limit); then `growing`, the AI's text still
// growing, when it goes on too. Joined as they came, with nothing between, so that a link, a code span or emphasis the
// cut fell inside draws whole. `starts`, when given, gets where each entry's text starts in it, the growing text's under
// the transcript's size.
std::string joinedReply(const Tab& tab, std::size_t entry, std::size_t count, const std::string* growing,
                        std::vector<std::pair<std::size_t, std::size_t>>* starts = nullptr) {
    std::string text;
    for (std::size_t j = entry; j < entry + count && j < tab.transcript.size(); ++j) {
        if (tab.transcript[j].kind != EntryKind::AI) continue;     // hidden between them (hide mode)
        if (starts) starts->push_back({j, text.size()});
        text += tab.transcript[j].text;
    }
    if (growing) {
        if (starts) starts->push_back({tab.transcript.size(), text.size()});
        text += *growing;
    }
    return text;
}

// ---------------------------------------------------------------------------------------------------------------------
// Records for what no kit part draws: the window's frame and background, the transcript's scroller and column, the chat
// bubbles, the prompt's rounded box, and the rows that place the kit's parts. One part per kind of node, and one recipe
// per group kind that switches on the part. Their text is the kit's (labels in the theme's roles), so no record here
// sets a font.

enum class Part : unsigned char {
    Window,
    Transcript,
    TranscriptAtEnd,
    PanelColumn,
    Column,
    Conversation,
    AssistantMessage,
    Centered,
    Entry,
    Bubble,
    PersonBubble,
    PendingBubble,
    CaptionBubble,
    MessageCard,
    FocusedCard,
    SelectorCard,
    SelectorLayer,
    AIPanels,
    SelectorBackground,
    ActionRow,
    ReplyRow,
    Footer,
    Prompt,
    StripRow,
    TabDivider,
    BoardBox,
    Tools,
    Cursor,
    ScannerSegment,
    Spacer,
    Paragraphs,
    ContinuedReply,     // a ReplyRow that continues the AI's reply above it, a paragraph's gap below it
    CreditsBubble,      // "Out of credits": a CaptionBubble's place and shape, dark red with a thin red outline
    SwitchBubble,       // "Switched to <email>": the same place and shape, light blue with a thin lighter blue outline
    CompactionBubble,   // "Compacting…" / "Compacted": the same place and shape, light blue with a lighter blue outline (the switch bubble's colours)
};

// The window's own scroll containers (the transcript, the help sheet) show no scrollbars, as before Prax
// drew them (its pin of 2026-11-30, d02474bf): they stay scrollable by the wheel, the keys and the trackpad.
constexpr PrLayoutScrollbarWidth kNoScrollbars = PrLayoutScrollbarWidth_None;

// The height of the kit text area with one line at text scale `k`, which the plus beside it centres on: the line, the
// area's padding of 4 px above and below (kit_input.cpp kAreaPadding), and its 1 px borders, which do not scale. The
// numbers are the kit's own, copied: Prax has no public query for a text area's height or padding (a request).
float oneLineArea(float k, float linePitch) {
    return linePitch * k + 2 * 4 + 2;
}

// The prompt box's padding above and below the text area, inside its 1 px border, so that with one line it is
// kPromptHeight tall.
float promptPadY(float k, float height, float linePitch) {
    return std::max(0.0f, (height * k - oneLineArea(k, linePitch)) / 2 - 1);
}

// The one left edge (docs/policy.md, "One left edge, one right edge"), from the left side of the prompt's box and of the
// conversation panel, which are both look.prompt.width of the window, centred: the prompt's text and its caret start
// here, and so does everything from the AI in the panel, the working strip's first cell among it (Glenn, 2026-11-30:
// the orange cursor "lines up vertically with the first pip in the knight rider bar always", and "the blue pip and
// text needs to move left"). The prompt's border and its padding; the panel's outline is drawn inside its box and
// takes no room.
// Whether the prompt's text node shows `text`: the area adds a space after a last line feed, so that line has a
// height.
bool showsPrompt(std::string_view leaf, std::string_view text) {
    return leaf == text || (leaf.size() == text.size() + 1 && leaf.starts_with(text) && leaf.back() == ' ' &&
                            text.ends_with('\n'));
}

float leftEdgeInset(const Look& look, float k) {
    return look.ui.prompt_border_width + look.prompt.paddingX * k;
}

float caretInset(const PromptStyle& prompt, float offset, float scale) {
    const float room = std::max(0.f, (prompt.height - prompt.caretHeight) / 2);
    return std::max(0.f, room + offset) * scale;
}

PrColor faded(PrColor c, float alpha) {
    c.a = alpha;
    return c;
}

PrColor linearGain(PrColor color, double gain) {
    const auto lit = [&](float channel) {
        return float(prColorTransferEncodeDouble(PrColorTransfer_Srgb,
            gain * prColorTransferDecodeDouble(PrColorTransfer_Srgb, channel)));
    };
    return {lit(color.r), lit(color.g), lit(color.b), color.a};
}

PrLayoutLength px(float v) {
    return prLayoutLengthPx(v);
}

void radius(PrLayoutDecorationStyle& d, float r) {
    for (PrLayoutLength& l : d.radii)
        l = px(r);
}

void padding(PrLayoutBoxStyle& box, float top, float right, float bottom, float left) {
    box.padding[PrRectSide_Top] = px(top);
    box.padding[PrRectSide_Right] = px(right);
    box.padding[PrRectSide_Bottom] = px(bottom);
    box.padding[PrRectSide_Left] = px(left);
}

// Each recipe holds its part and the text scale, in steps from 1 (style::textScale), so a new scale makes new records.
struct BoxRecipe {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Box;
    Part part;
    int16_t steps;
    bool flushTop = false;

    void make(const Look& look, PrLayoutBoxStyle& box) const {
        const float k = look.ui.scale(steps);
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        switch (part) {
            case Part::Window:
                box.display = PrLayoutDisplay_Flex;
                box.width = prLayoutLengthPercent(100);
                box.height = prLayoutLengthPercent(100);
                break;
            case Part::Transcript:
            case Part::TranscriptAtEnd:
                box.display = PrLayoutDisplay_Flex;
                box.minHeight = px(0);
                box.overflowX = PrLayoutOverflow_Hidden;
                box.overflowY = PrLayoutOverflow_Scroll;
                box.scrollbarWidth = kNoScrollbars;
                if (look.transcriptStyle.conversationPanel) {
                    box.width = prLayoutLengthPercent(look.prompt.width);
                    if (!flushTop) box.margin[PrRectSide_Top] = px(look.ui.footer_padding * k);
                    // Overflowing, the panel meets the divider: its top edge slides under the divider, which is the one line.
                    else box.margin[PrRectSide_Top] = px(-look.ui.output_border_width);
                    box.margin[PrRectSide_Left] = box.margin[PrRectSide_Right] = prLayoutLengthAuto();
                }
                // At the end, the transcript follows it (prUiFollowEnd), and the items in sight slide as entries arrive:
                // anchoring would hold the view on what showed instead, so it is off there.
                box.overflowAnchor =
                    part == Part::TranscriptAtEnd ? PrLayoutOverflowAnchor_None : PrLayoutOverflowAnchor_Auto;
                break;
            case Part::PanelColumn:
            case Part::Column:
                box.position = PrLayoutPosition_Relative;
                box.display = PrLayoutDisplay_Flex;
                box.width = prLayoutLengthPercent(part == Part::PanelColumn ? 100 : look.prompt.width);
                box.minHeight = prLayoutLengthPercent(100);
                box.margin[PrRectSide_Left] = prLayoutLengthAuto();
                box.margin[PrRectSide_Right] = prLayoutLengthAuto();
                if (part == Part::Column) padding(box, look.ui.column_inset * k, 0, 0, 0);
                if (flushTop) padding(box, look.ui.footer_padding * k, 0, 0, 0);
                break;
            case Part::AssistantMessage:
                // Everything from the AI starts on one left edge, the column's, where a command block's box starts: no
                // margin or inset of its own (docs/policy.md, "One left edge, one right edge"). A flow root keeps the
                // first line's negative margin inside the bubble.
                box.display = PrLayoutDisplay_FlowRoot;
                box.width = prLayoutLengthPercent(look.transcriptStyle.replyWidth);
                break;
            case Part::Conversation:
                box.position = PrLayoutPosition_Relative;
                box.display = PrLayoutDisplay_Flex;
                padding(box, look.ui.bubble_padding_y * k, look.ui.bubble_padding_x * k, caretInset(look.prompt, -look.prompt.caretOffsetY, k), leftEdgeInset(look, k));
                break;
            case Part::Centered:
                box.display = PrLayoutDisplay_Flex;
                box.margin[PrRectSide_Top] = prLayoutLengthAuto();
                box.margin[PrRectSide_Bottom] = prLayoutLengthAuto();
                break;
            case Part::Entry:
                // Align outgoing bubbles to the same inset from the panel's right and bottom edges.
                if (look.transcriptStyle.conversationPanel)
                    box.margin[PrRectSide_Right] = px(caretInset(look.prompt, -look.prompt.caretOffsetY, k) - look.ui.bubble_padding_x * k);
                [[fallthrough]];
            case Part::ReplyRow:
                box.display = PrLayoutDisplay_Flex;
                break;
            case Part::ContinuedReply:
                // The column's gap less a paragraph's is taken back above it: the AI's text reads on as one reply where
                // nothing shown stands between (docs/policy.md, "Hide mode").
                box.display = PrLayoutDisplay_Flex;
                box.margin[PrRectSide_Top] = px(-(look.ui.entry_gap - look.ui.line_pitch) * k);
                break;
            case Part::ActionRow:
                box.display = PrLayoutDisplay_Flex;
                box.width = prLayoutLengthPercent(look.ui.action_width);
                box.margin[PrRectSide_Left] = prLayoutLengthAuto();
                box.margin[PrRectSide_Right] = prLayoutLengthAuto();
                break;
            case Part::AIPanels:
                box.display = PrLayoutDisplay_Flex;
                box.position = PrLayoutPosition_Relative;
                box.minHeight = px(0);
                box.overflowX = box.overflowY = PrLayoutOverflow_Hidden;
                break;
            case Part::SelectorLayer:
                box.display = PrLayoutDisplay_Flex;
                box.position = PrLayoutPosition_Absolute;
                box.zIndexed = 1;
                for (auto& edge : box.inset) edge = px(0);
                break;
            case Part::SelectorBackground:
                box.display = PrLayoutDisplay_Block;
                box.position = PrLayoutPosition_Absolute;
                box.zIndexed = 1;
                box.inset[PrRectSide_Top] = box.inset[PrRectSide_Bottom] = prLayoutLengthPercent(-look.messageCard.verticalExtension);
                box.inset[PrRectSide_Left] = box.inset[PrRectSide_Right] =
                    prLayoutLengthPercent(-look.messageCard.sideExtension);
                break;
            case Part::SelectorCard:
            case Part::MessageCard:
            case Part::FocusedCard:
                box.display = PrLayoutDisplay_Flex;
                box.minWidth = px(0);
                box.maxWidth = prLayoutLengthPercent(100);
                padding(box, look.ui.bubble_padding_y * k, look.ui.bubble_padding_x * k, look.ui.bubble_padding_y * k, look.ui.bubble_padding_x * k);
                if (part == Part::SelectorCard) {
                    box.width = px(look.messageCard.selectorWidthEm * look.ui.body_size * k);
                    box.maxWidth = prLayoutLengthPercent(100 / (1 + 2 * look.messageCard.sideExtension / 100));
                    box.position = PrLayoutPosition_Relative;
                    box.zIndexed = 1;
                    box.padding[PrRectSide_Left] = px(look.ui.selector_padding_lines * look.ui.line_pitch * k);
                    box.padding[PrRectSide_Right] = box.padding[PrRectSide_Left];
                }
                break;
            case Part::PendingBubble:
            case Part::PersonBubble:
            case Part::Bubble:
                box.position = PrLayoutPosition_Relative;
                box.zIndexed = 1;
                box.display = PrLayoutDisplay_Block;
                box.maxWidth = prLayoutLengthPercent(part == Part::Bubble ? look.ui.bubble_max_percent : look.ui.person_bubble_max_percent);
                padding(box, look.ui.bubble_padding_y * k, look.ui.bubble_padding_x * k, look.ui.bubble_padding_y * k, look.ui.bubble_padding_x * k);
                break;
            case Part::CaptionBubble:
            case Part::CreditsBubble:
            case Part::SwitchBubble:
            case Part::CompactionBubble:
                box.display = PrLayoutDisplay_Block;
                box.maxWidth = prLayoutLengthPercent(look.transcriptStyle.replyWidth);
                padding(box, look.transcriptStyle.captionPaddingY * k, look.transcriptStyle.captionPaddingX * k,
                    look.transcriptStyle.captionPaddingY * k, look.transcriptStyle.captionPaddingX * k);
                break;
            case Part::Footer:
                box.display = PrLayoutDisplay_Flex;
                padding(box, look.ui.footer_padding * k, 0, look.ui.footer_padding * k, 0);
                break;
            case Part::Prompt:
                box.position = PrLayoutPosition_Relative;
                box.display = PrLayoutDisplay_Flex;
                box.width = prLayoutLengthPercent(look.prompt.width);
                padding(box, promptPadY(k, look.prompt.height, look.ui.line_pitch), look.prompt.paddingX * k, promptPadY(k, look.prompt.height, look.ui.line_pitch),
                    leftEdgeInset(look, k) - look.ui.prompt_border_width);
                for (PrLayoutUnit& b : box.border)
                    b = prLayoutUnitFromPx(look.ui.prompt_border_width);
                break;
            case Part::TabDivider:
                box.height = px(look.ui.tab_divider_height);
                // It stands over the panel's top edge when the panel meets it (Part::Transcript).
                box.position = PrLayoutPosition_Relative;
                box.zIndexed = 1;
                break;
            case Part::StripRow:
                box.display = PrLayoutDisplay_Flex;
                box.height = px(look.tabs.height * k + look.ui.strip_border_height);
                break;
            case Part::BoardBox:
                box.display = PrLayoutDisplay_Flex;
                box.minHeight = px(0);
                box.overflowX = PrLayoutOverflow_Hidden;
                box.overflowY = PrLayoutOverflow_Hidden;
                break;
            case Part::Tools:
                box.position = PrLayoutPosition_Relative;
                box.display = PrLayoutDisplay_Flex;
                box.maxWidth = prLayoutLengthPercent(look.transcriptStyle.replyWidth);
                padding(box, look.transcriptStyle.captionPaddingY * k, look.transcriptStyle.captionPaddingX * k,
                    look.transcriptStyle.captionPaddingY * k, look.transcriptStyle.captionPaddingX * k);
                if (look.transcriptStyle.toolChevron)
                    box.padding[PrRectSide_Left] = px((look.transcriptStyle.captionPaddingX +
                        look.transcriptStyle.toolChevronSize + look.transcriptStyle.toolChevronGap) * k);
                box.minWidth = px(0);
                box.overflowX = PrLayoutOverflow_Hidden;
                break;
            case Part::ScannerSegment:
                box.display = PrLayoutDisplay_Block;
                box.width = px(look.prompt.segmentSize(k).x);
                box.height = px(look.prompt.segmentSize(k).y);
                break;
            case Part::Cursor:
                // Just under the last text: the column's gap less look.ui.cursor_gap is taken back above it.
                box.display = PrLayoutDisplay_Block;
                box.width = px(look.prompt.segmentSize(k).x);
                box.height = px(look.prompt.segmentSize(k).y);
                box.margin[PrRectSide_Top] = px(-(look.ui.entry_gap - look.ui.cursor_gap) * k);
                break;
            case Part::Spacer:
                // In place of the transcript's items out of sight: its height is placed each round (prKitPlace).
                box.display = PrLayoutDisplay_Block;
                break;
            case Part::Paragraphs:
                // The open entry, a label a paragraph, so that only its last paragraph is set again as it grows.
                box.display = PrLayoutDisplay_Flex;
                box.minWidth = px(0);
                break;
        }
    }
};

struct DecorationRecipe {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Decoration;
    Part part;
    int16_t steps;
    bool flushTop = false;

    void make(const Look& look, PrLayoutDecorationStyle& d) const {
        const float k = look.ui.scale(steps);
        switch (part) {
            case Part::Window:
                d.background = prColor16FromColor(look.overlay ? faded(rgb(look.colors.background), look.overlayOpacity) : rgb(look.colors.background));
                break;
            case Part::Transcript:
            case Part::TranscriptAtEnd:
                if (look.flags.opaque_history_backdrop)
                    d.background = prColor16FromColor(rgb(look.colors.background));
                // The viewport owns the border so all four edges stay visible while history scrolls.
                if (look.transcriptStyle.conversationPanel) {
                    d.background = prColor16FromColor(rgb(look.transcriptStyle.panelFill.value_or(look.tabs.fill)));
                    d.outlineStyle = PrDrawBorderStyle_Solid;
                    d.outlineColor = prColor16FromColor(rgb(look.colors.output_border));
                    d.outlineWidth = prLayoutUnitFromPx(look.ui.output_border_width);
                    d.outlineOffset = prLayoutUnitFromPx(-look.ui.output_border_width);
                    radius(d, look.transcriptStyle.radius * k);
                    if (flushTop) std::fill_n(d.radii, 4, px(0)); // Both axes of the two upper corners.
                }
                break;
            case Part::TabDivider:
                d.background = prColor16FromColor(rgb(look.tabs.divider));
                break;
            case Part::StripRow:
                d.background = prColor16FromColor(faded(rgb(look.tabs.fill), look.tabs.opacity));
                break;
            case Part::SelectorBackground:
            case Part::SelectorCard:
            case Part::MessageCard:
            case Part::FocusedCard:
                d.background = prColor16FromColor(rgb(look.messageCard.fill));
                radius(d, look.messageCard.radius * k);
                if (part == Part::FocusedCard) {
                    d.outlineStyle = PrDrawBorderStyle_Solid;
                    d.outlineColor = prColor16FromColor(rgb(look.messageCard.ink));
                    d.outlineWidth = prLayoutUnitFromPx(look.ui.focused_outline_width * k);
                    d.outlineOffset = prLayoutUnitFromPx(-look.ui.focused_outline_inset * k);
                }
                break;
            case Part::PendingBubble:
            case Part::PersonBubble:
            case Part::Bubble:
            case Part::CaptionBubble:
            case Part::Tools:
                d.background = prColor16FromColor(rgb(look.transcriptStyle.fill));
                radius(d, look.transcriptStyle.radius * k);
                if ((part == Part::Bubble || part == Part::PersonBubble) && look.transcriptStyle.sentOutlineWidth > 0) {
                    d.outlineStyle = PrDrawBorderStyle_Solid;
                    d.outlineColor = prColor16FromColor(rgb(look.transcriptStyle.sentOutlineInk));
                    d.outlineWidth = prLayoutUnitFromPx(look.transcriptStyle.sentOutlineWidth * k);
                    d.outlineOffset = -d.outlineWidth;
                }
                break;
            case Part::CreditsBubble: {
                // The notice bubble's shape in dark red, outlined a point wide in a brighter red inside its own rounded
                // edge (credits_bubble.h; Glenn, 2026-11-30).
                d.background = prColor16FromColor(rgb(look.colors.credits_fill));
                radius(d, look.transcriptStyle.radius * k);
                d.outlineStyle = PrDrawBorderStyle_Solid;
                d.outlineColor = prColor16FromColor(rgb(look.colors.credits_outline));
                d.outlineWidth = prLayoutUnitFromPx(look.ui.credits_outline_width * k);
                d.outlineOffset = -d.outlineWidth;
                break;
            }
            case Part::SwitchBubble: {
                // The account-switch bubble: the same shape in light blue, outlined in a lighter blue (credits_bubble.h).
                d.background = prColor16FromColor(rgb(look.colors.switch_fill));
                radius(d, look.transcriptStyle.radius * k);
                d.outlineStyle = PrDrawBorderStyle_Solid;
                d.outlineColor = prColor16FromColor(rgb(look.colors.switch_outline));
                d.outlineWidth = prLayoutUnitFromPx(look.ui.credits_outline_width * k);
                d.outlineOffset = -d.outlineWidth;
                break;
            }
            case Part::CompactionBubble: {
                // The compaction bubble: the same shape in light blue, outlined in a lighter blue, both the policy's
                // (transcript_style.compaction; docs/compaction.md).
                d.background = prColor16FromColor(rgb(look.transcriptStyle.compaction.fill));
                radius(d, look.transcriptStyle.radius * k);
                d.outlineStyle = PrDrawBorderStyle_Solid;
                d.outlineColor = prColor16FromColor(rgb(look.transcriptStyle.compaction.outline));
                d.outlineWidth = prLayoutUnitFromPx(look.ui.credits_outline_width * k);
                d.outlineOffset = -d.outlineWidth;
                break;
            }
            case Part::Prompt:
                d.background = prColor16FromColor(rgb(look.prompt.fill));
                for (int side = 0; side < PrRectSide_Count; ++side) {
                    d.borderColor[side] = prColor16FromColor(rgb(look.prompt.border));
                    d.borderStyle[side] = PrDrawBorderStyle_Solid;
                }
                radius(d, look.prompt.radius * k);
                break;
            default:
                break;
        }
    }
};

struct FlexRecipe {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Flex;
    Part part;
    int16_t steps;

    void make(const Look& look, PrLayoutFlexStyle& flex) const {
        const float k = look.ui.scale(steps);
        switch (part) {
            case Part::Window:
                flex.direction = PrLayoutFlexDirection_Column;
                break;
            case Part::AIPanels:
            case Part::Transcript:
            case Part::TranscriptAtEnd:
                // It starts at the newest entry and stays there as entries arrive (prUiFollowEnd, in transcript()), and
                // scroll anchoring holds a view scrolled up in place.
                flex.direction = PrLayoutFlexDirection_Column;
                flex.grow = 1;
                flex.basis = px(0);
                break;
            case Part::Conversation:
                flex.grow = 1;
                [[fallthrough]];
            case Part::PanelColumn:
            case Part::Column:
                flex.direction = PrLayoutFlexDirection_Column;
                flex.justifyContent = PrLayoutAlignment_FlexEnd;
                flex.rowGap = px(look.ui.entry_gap * k);
                flex.shrink = 0;
                break;
            case Part::Centered:
                flex.direction = PrLayoutFlexDirection_Column;
                flex.alignItems = PrLayoutAlignment_Center;
                break;
            case Part::SelectorLayer:
            case Part::ActionRow:
                flex.direction = PrLayoutFlexDirection_Column;
                flex.grow = 1;
                flex.basis = px(0);
                flex.alignItems = PrLayoutAlignment_Center;
                flex.justifyContent = PrLayoutAlignment_Center;
                break;
            case Part::SelectorCard:
            case Part::MessageCard:
            case Part::FocusedCard:
                flex.direction = PrLayoutFlexDirection_Column;
                flex.shrink = 0;
                break;
            case Part::ReplyRow:
            case Part::ContinuedReply:
                flex.direction = PrLayoutFlexDirection_Column;
                flex.alignItems = PrLayoutAlignment_FlexStart;
                break;
            case Part::Entry:
                flex.direction = PrLayoutFlexDirection_Column;
                flex.alignItems = PrLayoutAlignment_FlexEnd;
                break;
            case Part::Footer:
                flex.direction = PrLayoutFlexDirection_Column;
                flex.alignItems = PrLayoutAlignment_Center;
                flex.shrink = 0;
                break;
            case Part::Prompt:
                flex.direction = PrLayoutFlexDirection_Row;
                flex.alignItems = PrLayoutAlignment_FlexEnd;
                flex.columnGap = px(look.prompt.gap * k);
                flex.shrink = 0;
                break;
            case Part::TabDivider:
                flex.shrink = 0;
                break;
            case Part::StripRow:
                flex.direction = PrLayoutFlexDirection_Row;
                flex.shrink = 0;
                break;
            case Part::BoardBox:
                flex.direction = PrLayoutFlexDirection_Column;
                flex.grow = 1;
                flex.basis = px(0);
                break;
            case Part::Tools:
                flex.alignSelf = PrLayoutAlignment_FlexStart;
                flex.direction = PrLayoutFlexDirection_Column;
                flex.rowGap = px(look.transcriptStyle.toolGap * k);
                flex.shrink = 0;
                break;
            case Part::Cursor:
                flex.alignSelf = PrLayoutAlignment_FlexStart;
                flex.shrink = 0;
                break;
            case Part::Spacer:
                flex.shrink = 0;
                break;
            case Part::Paragraphs:
                // The blank line between two paragraphs, as the one label drew it.
                flex.direction = PrLayoutFlexDirection_Column;
                flex.rowGap = px(look.ui.line_pitch * k);
                flex.shrink = 0;
                break;
            default:
                break;
        }
    }
};

struct StackLevel {
    int level;
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Effect;
    void make(const Look&, PrLayoutEffectStyle& effect) const { effect.zIndex = level; }
};

// The stack level of the selected tab's label while a menu joined to its tab shows (joinedPanel): above the menu's layer
// (StackLevel{2}), so the label stands over the one shape.
constexpr int32_t kJoinedLabelLevel = 3;

// The stack level of a modal card's outline (Builder::modalOutline) inside its card: above all the card holds.
constexpr int32_t kModalOutlineLevel = 1000;

PrLayoutStyleIndex style(PrUi* ui, const Look& look, Part p, bool flushTop = false) {
    int16_t s = static_cast<int16_t>(look.textSteps);
    if (p == Part::SelectorLayer)
        return pr::uiStyle(ui, look, BoxRecipe{p, s}, FlexRecipe{p, s}, StackLevel{2});
    if (p == Part::SelectorBackground)
        return pr::uiStyle(ui, look, BoxRecipe{p, s}, DecorationRecipe{p, s}, StackLevel{-1});
    if (p == Part::PendingBubble || p == Part::Bubble || p == Part::PersonBubble)
        return pr::uiStyle(ui, look, BoxRecipe{p, s}, DecorationRecipe{p, s}, StackLevel{1});
    if (p == Part::TabDivider)
        return pr::uiStyle(ui, look, BoxRecipe{p, s}, DecorationRecipe{p, s}, FlexRecipe{p, s}, StackLevel{2});
    return pr::uiStyle(ui, look, BoxRecipe{p, s, flushTop}, DecorationRecipe{p, s, flushTop}, FlexRecipe{p, s});
}

// The state cursor's colour: its state's OKLCH colour (cursor.h) at a breath level, in sRGB for the layout. Its fill, and
// the glow around it.
PrColor cursorFill(const Look& look, CursorState state, int level) {
    Oklch c{};
    const auto& s = look.ui;
    switch (state) {
        case CursorState::Busy: {
            const float f = float(std::clamp(level, 0, kBreathLevels - 1)) / (kBreathLevels - 1);
            c = {std::lerp(s.cursor_busy_dim_lightness, s.cursor_busy_bright_lightness, f),
                 std::lerp(s.cursor_busy_dim_chroma, s.cursor_busy_bright_chroma, f),
                 std::lerp(s.cursor_busy_dim_hue, s.cursor_busy_bright_hue, f)};
            break;
        }
        case CursorState::Working: c = {s.cursor_working_lightness, s.cursor_working_chroma, s.cursor_working_hue}; break;
        case CursorState::Idle: c = {s.cursor_idle_lightness, s.cursor_idle_chroma, s.cursor_idle_hue}; break;
        case CursorState::Down: c = {s.cursor_down_lightness, s.cursor_down_chroma, s.cursor_down_hue}; break;
        case CursorState::Lost: c = {s.cursor_lost_lightness, s.cursor_lost_chroma, s.cursor_lost_hue}; break;
        case CursorState::None: break;
    }
    const double in[3] = {c.l, c.c, c.h};
    double out[3] = {};
    prColorConvert(PrColorSpace_Oklch, PrColorSpace_Srgb, in, out);
    auto channel = [](double v) { return float(std::clamp(v, 0.0, 1.0)); };
    return PrColor{channel(out[0]), channel(out[1]), channel(out[2]), 1};
}

// The state cursor's fill at a breath level. One record per state and level (kBreathLevels for the busy one), so the
// breathe makes a bounded set of records.
struct CursorRecipe {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Decoration;
    unsigned char state;
    unsigned char level;
    int16_t steps;

    void make(const Look& look, PrLayoutDecorationStyle& d) const {
        d.background = prColor16FromColor(cursorFill(look, CursorState(state), level));
        radius(d, look.prompt.caretRadius * look.ui.scale(steps));
    }
};

// One lamp of the scanner, an incandescent lamp as KITT's was (Glenn, 2026-11-30: "Give it the 80s knight rider
// vibe"): `body` is its colour, the scanner's ink at its light (its rim, and the glow around it); `core` is its middle,
// where the filament burns toward white. Its brightness goes with the square of its light and its white with the cube,
// so a lamp the head leaves cools as a bulb does, not down a straight ramp: its white core goes first, then its colour
// falls fast and dies away into the dark housing (an unlit lamp, the ink at ui_style scanner_dim_gain).
// ui_style scanner_core is how near white the head burns, 0 to 1. Both are in extended sRGB: on a display with
// headroom the head's linear light goes up to the scanner's peak.
struct ScannerLamp {
    PrColor body, core;
};

// `ink` is the lamp's colour lit: the scanner's blue, or the prompt caret's orange (Builder::promptCaret).
ScannerLamp scannerLamp(const Look& look, uint8_t level, uint16_t peak, uint8_t activity, std::optional<unsigned> ink = {}) {
    const auto off = rgb(look.prompt.fill);
    const auto on = rgb(ink.value_or(look.transcriptStyle.scannerInk.value_or(look.tabs.selectedFill)));
    const double light = level / 255.0;
    const double gain = std::lerp(double(look.ui.scanner_dim_gain), peak / 64.0, light * light);
    const double hot = std::clamp(double(look.ui.scanner_core), 0.0, 1.0) * light * light * light;
    auto channel = [&](float a, float b, double white) {
        if (activity == 0) return a;
        const auto idle = prColorTransferDecodeDouble(PrColorTransfer_Srgb, a);
        const auto lit = std::lerp(prColorTransferDecodeDouble(PrColorTransfer_Srgb, b), 1.0, white) * gain;
        return float(prColorTransferEncodeDouble(PrColorTransfer_Srgb, std::lerp(idle, lit, activity / 255.0)));
    };
    return {{channel(off.r, on.r, 0), channel(off.g, on.g, 0), channel(off.b, on.b, 0), 1},
            {channel(off.r, on.r, hot), channel(off.g, on.g, hot), channel(off.b, on.b, hot), 1}};
}

// Quantize light, not position, so adjacent lamps crossfade and the style cache stays bounded. The lamp's fill is its
// core; its rim and its glow are shadows (Builder::glowAround).
struct ScannerLight {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Decoration;
    uint8_t level;
    int16_t steps;
    uint16_t peak; // linear-light gain in sixty-fourths
    uint8_t activity;

    void make(const Look& look, PrLayoutDecorationStyle& d) const {
        d.background = prColor16FromColor(scannerLamp(look, level, peak, activity).core);
        radius(d, look.prompt.caretRadius * look.ui.scale(steps));
    }
};

// A lamp's glow and rim (Builder::glowAround), `cell` px wide: its glow (ui_style scanner_glow_radius,
// scanner_glow_strength) cools with the lamp, the square of its light, so the head blooms and the tail's glow goes
// before its colour does; an unlit lamp has none. As the strip settles to the stopped cell (`activity` falling), the
// glow becomes the cursor's (cursor_glow_*). The rim is the lamp's colour inside its edge, round the core burning toward
// white; `hot` says the core is whiter than the rim, so the rim shows. The scanner's lamps and the prompt's caret are
// both drawn with it.
struct LampGlow {
    double strength = 0;
    float reach = 0;
    PrLayoutShadow rim{};
    bool hot = false;
};

LampGlow lampGlow(const Look& look, const ScannerLamp& lamp, uint8_t level, uint8_t activity, float cell, float k) {
    const double l = level / 255.0, a = activity / 255.0;
    LampGlow out;
    out.strength = std::lerp(double(look.ui.cursor_glow_strength), look.ui.scanner_glow_strength * l * l, a);
    out.reach = std::lerp(look.ui.cursor_glow_radius, look.ui.scanner_glow_radius, float(a)) * k;
    const auto body = prColor16FromColor(lamp.body), core = prColor16FromColor(lamp.core);
    out.rim = PrLayoutShadow{.blur = cell * 0.55f, .spread = cell * 0.06f, .color = body, .inset = true};
    out.hot = std::memcmp(&body, &core, sizeof body) != 0;
    return out;
}

PrLayoutStyleIndex cursorStyle(PrUi* ui, const Look& look, CursorState state, int level) {
    int16_t s = static_cast<int16_t>(look.textSteps);
    return pr::uiStyle(ui, look, BoxRecipe{Part::Cursor, s},
        CursorRecipe{static_cast<unsigned char>(state), static_cast<unsigned char>(level), s},
        FlexRecipe{Part::Cursor, s});
}

// ---------------------------------------------------------------------------------------------------------------------
// The tree.

PrStringView sv(std::string_view s) {
    return PrStringView{s.data(), s.size()};
}

// The kit's id of the tab each strip holds but no round declares (syncTabs).
constexpr uint64_t kNoTab = ~uint64_t(0);

// The codecs reply images decode with: made once and kept for the life of the process, since the layout tree keeps each
// picture (and so its codec) as long as it draws it, which can be past any one view.
const PrImageCodecSet* replyImageCodecs() {
    static const PrCompressCodecSet* compress = prCompressCodecSetCreateDefault();
    static const PrImageCodecSet* images = compress ? prImageCodecSetCreateDefault(compress) : nullptr;
    return images;
}

PrKitTextStyle textStyle(PrKitTextRole role, PrKitTone tone, PrKitTextAlign align = PrKitTextAlign_Start) {
    return PrKitTextStyle{.role = role, .tone = tone, .wrap = PrKitWrap_Auto, .align = align, .preserve = true};
}

// Dedicated theme slots keep transcript colors independent of controls and the sign-in card.
// The hanging indent of a code line's next lines when it wraps, in the body's em.
constexpr float kCodeHangingEm = 2;
constexpr PrKitTone kChatTone = PrKitTone_AxisX;
constexpr PrKitTone kPersonTone = PrKitTone_AxisW;
constexpr PrKitTone kNoticeTone = PrKitTone_AxisY;
constexpr PrKitTone kStatusTone = PrKitTone_AxisZ;

// The dashed outline of the held bubble, not yet sent (pending_outline_width, its dashes marching).
// Command-L on an AI's tab, or /load typed in it (Glenn, 2026-12-05: "cmd-L and /load are the same!"): its archived
// sessions, newest first, the first page asked at once. The one path for both. True when the modal opened.
bool openArchivedSessions(View& view, Model& model) {
    if (!model.tab_count() || model.tab(model.active()).kind != TabKind::AI) return false;
    const Tab& tab = model.tab(model.active());
    if (tab.primaryChat()) {
        view.problem = "The primary conversation is one session: it has no archived sessions.";
        return false;
    }
    if (!view.askArchived) return false;
    view.archived.close();
    view.archived.tab = tab.id;
    view.archived.ai = tab.name;
    view.archived.asking = true;
    // Drawn and keyed as the model picker is: the selector the window policy declares for choice_kind "load".
    view.choiceKind = "load";
    view.choiceTab = tab.id;
    view.choiceValue.clear();
    view.askArchived(tab.name, 0);
    return true;
}

void paintBubbleOutline(const View& view, PrVec2 size, PrDrawList* list) {
    const auto& look = *view.look;
    const auto& settings = look.transcriptStyle;
    const float scale = look.ui.scale(look.textSteps);
    const float width = settings.pendingOutlineWidth * scale;
    const auto dash = pendingDashPattern(size.x, size.y, width, settings.radius * scale,
        look.ui.pending_dash_length, look.ui.pending_dash_gap, view.pendingDashStep);
    if (!dash.draw) return;
    const float pattern[] = {dash.dash, dash.gap};
    auto stroke = prDrawStrokeDefault();
    stroke.shape.width = dash.width;
    if (dash.dashed) {
        stroke.shape.dashes = pattern;
        stroke.shape.dashCount = 2;
        stroke.shape.dashOffset = dash.dashOffset;
    }
    PrDrawPaint paint{};
    paint.color = prColor16FromColor(rgb(look.prompt.caretInk));
    paint.stroke = &stroke;
    prDrawListCornerRect(list, prCornerRectRound({dash.inset, dash.inset, size.x - dash.inset, size.y - dash.inset},
        dash.radius), paint);
}

void paintPendingOutline(void* context, PrVec2 size, PrDrawList* list) {
    paintBubbleOutline(*static_cast<View*>(context), size, list);
}


// The Lost cursor (cursor.h CursorLook::Outline): the idle cell's size and place, hollow, a kLostOutlinePoints stroke
// in the prompt's grey (the idle cell's fill), with the caret's corner radius, steady. Never filled, so it is never
// the idle square.
void paintLostOutline(void* context, PrVec2 size, PrDrawList* list) {
    const auto& look = *static_cast<const View*>(context)->look;
    const float scale = look.ui.scale(look.textSteps);
    const float width = kLostOutlinePoints * scale;
    const float inset = width * 0.5f;
    if (size.x <= width || size.y <= width) return;
    auto stroke = prDrawStrokeDefault();
    stroke.shape.width = width;
    PrDrawPaint paint{};
    paint.color = prColor16FromColor(rgb(look.prompt.fill));
    paint.stroke = &stroke;
    prDrawListCornerRect(list, prCornerRectRound({inset, inset, size.x - inset, size.y - inset},
        std::max(0.f, look.prompt.caretRadius * scale - inset)), paint);
}

void copyFrom(View& view, const std::string& text) {
    if (text.empty() || !view.copy || !view.copy(text)) return;
    view.chirp(view.windowApp.surface.copyChirp);
}

struct Builder {
    View& view;
    PrKit* kit;
    PrUi* ui;
    PrLayoutTree* tree;
    const Look& look;
    Model& model;

    // The text scale the look and the kit's theme are at.
    float k() const {
        return look.ui.scale(look.textSteps);
    }

    PrLayoutNode element(PrLayoutNode parent, Part p, PrUiFlags flags = 0, PrUiKey key = 0) {
        return prUiElement(ui, parent, key, style(ui, look, p), flags);
    }

    PrLayoutNode label(PrLayoutNode parent, std::string_view text, PrKitTextStyle s) {
        return prKitLabel(kit, parent, PrKitLabel{.key = 0, .text = sv(text)}, s);
    }

    void ink(PrLayoutNode node, unsigned color, bool inlineBox = false, double gain = 1) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        if (inlineBox) record.groups[PrLayoutGroup_Box] = prLayoutStyleDefault().groups[PrLayoutGroup_Box];
        auto& group = record.groups[PrLayoutGroup_Color];
        auto colors = prLayoutColorStyleRecord(tree, group);
        colors.color = prColor16FromColor(gain == 1 ? rgb(color) : linearGain(rgb(color), gain));
        group = prLayoutColorStyleIntern(tree, &colors);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    void caption(PrLayoutNode parent, std::string_view text, PrKitTextStyle appearance) {
        if (!text.empty())
            label(element(parent, Part::CaptionBubble), text, appearance);
    }

    // The phone's list of AIs (docs/voice.md): one row per tab, in the strip's order and with its titles, centred in
    // the room above the microphone while the rows fit, and under the finger (FingerScroll) when they do not; a tap on
    // a row opens its tab. Below, the microphone: a prompt spoken here goes to the AI named (or the first), and who it
    // went to and the reply show here, with the way into that AI's tab.
    void phoneMenu(PrLayoutNode window) {
        view.menuShown = true;
        PrKitBoxStyle screen{};
        screen.place.flex = PrKitFlex_Fill;
        screen.align = PrKitAlign_Stretch;
        const auto root = prKitBox(kit, window, {.key = prHashString(sv("phone-menu"), 0)}, screen);

        // The range: the content's height less the viewport's, from the last layout.
        auto height = [&](PrLayoutNode node) {
            if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return 0.f;
            const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Layout));
            return std::max(0.f, r.bottom - r.top);
        };
        const float viewH = height(view.menuViewport), contentH = height(view.menuContent);
        if (viewH > 0) view.menuScroll.setRange(contentH - viewH, viewH);
        view.menuScroll.frame(view.time);

        PrKitBoxStyle viewport{};
        viewport.overflow = PrKitOverflow_Clip;
        viewport.place.flex = PrKitFlex_Fill;
        viewport.align = PrKitAlign_Stretch;
        const auto clip = prKitBox(kit, root, {.key = prHashString(sv("phone-menu-viewport"), 0)}, viewport);
        view.menuViewport = clip;
        PrKitBoxStyle column{};
        column.justify = PrKitJustify_Center;
        column.align = PrKitAlign_Start;  // one left edge, as everything in nexus aligns left
        column.gap = 0.25f * kLinePitch * k();
        column.padding = {0.5f * kLinePitch * k(), kLinePitch * k(), 0.5f * kLinePitch * k(), kLinePitch * k()};
        column.place.minHeight = prKitPercent(100);
        column.place.flex = PrKitFlex_Fixed;
        column.place.margin.top = -float(view.menuScroll.offset());
        const auto list = prKitBox(kit, clip, {.key = prHashString(sv("phone-menu-list"), 0)}, column);
        view.menuContent = list;
        if (model.tab_count() == 0) {
            caption(list, "No AIs yet: the server sends them once it is reached.",
                textStyle(PrKitTextRole_Body, kStatusTone));
        }
        const auto& titles = view.windowApp.surface.tabTitles;
        std::vector<std::size_t> rows;
        if (const auto& order = view.windowApp.surface.menuTabs) {
            for (const auto i : *order)
                if (i < model.tab_count()) rows.push_back(i);
        } else {
            for (std::size_t i = 0; i < model.tab_count(); ++i) rows.push_back(i);
        }
        for (const auto i : rows) {
            const auto& tab = model.tab(i);
            const std::string title = i < titles.size() ? titles[i] : std::string(label(tab));
            const auto row = prKitButton(kit, list, {.key = prHashString(sv("menu/" + std::to_string(tab.id)), 0)},
                                         {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Lg});
            PrKitPlace place{};
            place.height = prKitPx(1.9f * kLinePitch * k());
            place.flex = PrKitFlex_Fixed;
            prKitPlace(kit, row, place);
            label(row, title, textStyle(PrKitTextRole_Title, kChatTone));
            if (!asking && prKitActivated(kit, row) && !view.menuScroll.dragging()) {
                model.select_tab(i);
                view.phoneMenu = false;
            }
        }
        // The policy's own rows after the tabs (menu_rows): each runs its window command as its shortcut would. Hide
        // mode's row is a setting, checked while it is on (the account menu's mark), and the list stays; any other
        // row leaves the list for what it opened.
        for (const auto& extra : view.windowApp.surface.menuRows) {
            const bool setting = extra.command.command == WindowCommand::HideMode;
            const auto row = prKitButton(kit, list, {.key = prHashString(sv("menu-row/" + extra.title), 0)},
                                         {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Lg});
            PrKitPlace place{};
            place.height = prKitPx(1.9f * kLinePitch * k());
            place.flex = PrKitFlex_Fixed;
            prKitPlace(kit, row, place);
            label(row, extra.title, textStyle(PrKitTextRole_Title, kChatTone));
            if (setting && view.hideMode) {
                const auto mark = label(row, " " + view.windowApp.surface.accountMenu.mark,
                                        textStyle(PrKitTextRole_Title, kChatTone));
                ink(mark, view.windowApp.surface.accountMenu.markInk);
            }
            if (!asking && prKitActivated(kit, row) && !view.menuScroll.dragging()) {
                if (!setting) view.phoneMenu = false;
                shortcut(extra.command);
            }
        }
        if (view.voice && view.windowApp.surface.voiceMic) menuTalk(root);
    }

    // The list's microphone, at the bottom in reach of the thumb: what is heard as it forms, who the prompt went to and
    // the reply, the way into that AI's tab, and the button.
    void menuTalk(PrLayoutNode root) {
        const auto& voice = *view.voice;
        PrKitBoxStyle area{};
        area.align = PrKitAlign_Center;
        area.gap = 0.25f * kLinePitch * k();
        area.padding = {0.25f * kLinePitch * k(), kLinePitch * k(), 1.25f * kLinePitch * k(), kLinePitch * k()};
        area.place.flex = PrKitFlex_Fixed;
        const auto bottom = prKitBox(kit, root, {.key = prHashString(sv("phone-menu-talk"), 0)}, area);
        auto body = textStyle(PrKitTextRole_Body, kChatTone, PrKitTextAlign_Center);
        body.wrap = PrKitWrap_Wrap;
        const auto small = textStyle(PrKitTextRole_BodySmall, kStatusTone, PrKitTextAlign_Center);
        if (voice.listening) {
            if (!voice.heard.empty()) caption(bottom, voice.heard, body);
        } else if (!voice.to.empty()) {
            caption(bottom, voice.line, small);
            if (!voice.replyText.empty()) {
                // The reply's end, as much as fits a few lines: the whole of it is in the AI's tab.
                std::string tail = voice.replyText;
                constexpr std::size_t kTail = 280;
                if (tail.size() > kTail) {
                    std::size_t cut = tail.size() - kTail;
                    while (cut < tail.size() && (static_cast<unsigned char>(tail[cut]) & 0xC0) == 0x80) ++cut;
                    tail = "\u2026" + tail.substr(cut);
                }
                caption(bottom, tail, body);
            }
            const auto open = prKitButton(kit, bottom, {.key = prHashString(sv("phone-menu-open"), 0),
                                                        .text = sv("Open " + voice.toTitle),
                                                        .icon = PrStudioIconKind_ChevronRight},
                                          {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
            if (!asking && prKitActivated(kit, open) && voice.openTo) voice.openTo();
        } else if (!voice.line.empty()) {
            caption(bottom, voice.line, small);
        }
        const char* say = voice.asking ? "Allow\u2026" : voice.listening ? "Done" : voice.speaking ? "Talk over" : "Talk";
        const auto mic = prKitButton(kit, bottom, {.key = prHashString(sv("phone-menu-mic"), 0), .text = sv(say),
                                                   .icon = PrStudioIconKind(voice.listening ? PrStudioIconKind_Stop : PrStudioIconKind_Audio),
                                                   .selected = voice.listening},
                                     {.variant = PrKitButtonVariant_Primary, .size = PrKitControlSize_Lg});
        if (!asking && prKitActivated(kit, mic) && voice.press) voice.press();
    }

    // The way back from a tab to the phone's menu: a back chevron alone (no words), laid over the bar, and the AI's
    // title centred on the window's width whatever the chevron's, kept clear of it by the same room on both sides, and
    // shortened at its end with an ellipsis when it does not fit that room.
    void phoneBack(PrLayoutNode window) {
        const float edge = 0.5f * kLinePitch * k();
        const float clear = edge + 2.2f * kLinePitch * k();  // the chevron's room, kept on both sides of the title
        PrKitBoxStyle bar{};
        bar.align = PrKitAlign_Stretch;
        const auto stack = prKitStack(kit, window, {.key = prHashString(sv("phone-back"), 0)}, bar);
        PrKitBoxStyle room{};
        room.direction = PrKitDirection_Row;
        room.justify = PrKitJustify_Center;
        room.align = PrKitAlign_Center;
        room.padding = {0.25f * kLinePitch * k(), clear, 0, clear};
        room.place.minHeight = prKitPx(2.2f * kLinePitch * k());
        room.overflow = PrKitOverflow_Clip;
        const auto titleRoom = prKitBox(kit, stack, {.key = prHashString(sv("phone-title-room"), 0)}, room);
        view.phoneTitleRoom = titleRoom;
        const PrLayoutNode lastTitle = view.phoneTitle;  // the last layout's, which fitPhoneTitle measures
        view.phoneTitle = kPrLayoutNodeNone;
        if (model.tab_count()) {
            const auto& tab = model.tab(model.active());
            const auto& titles = view.windowApp.surface.tabTitles;
            const std::string title = model.active() < titles.size() ? titles[model.active()] : std::string(label(tab));
            fitPhoneTitle(title, lastTitle);
            auto style = textStyle(PrKitTextRole_Heading, kChatTone, PrKitTextAlign_Center);
            style.wrap = PrKitWrap_Nowrap;
            view.phoneTitle = label(titleRoom, view.phoneTitleShown, style);
            PrKitPlace whole{};
            whole.flex = PrKitFlex_Fixed;  // never squeezed: a title wider than its room is shortened, above
            prKitPlace(kit, view.phoneTitle, whole);
            // The phone has no tab strip: an AI's name at the top of its page is where the account menu drops from, as
            // from the active tab elsewhere (routeAccountMenu), with the touch forms of Command-H, Command-M and
            // Command-E after its accounts (touch_keys.h).
            if (tab.kind == TabKind::AI) view.menuAnchor = view.menuAnchorText = view.phoneTitle;
        }
        PrKitBoxStyle over{};
        over.direction = PrKitDirection_Row;
        over.align = PrKitAlign_Center;
        over.padding = {0.25f * kLinePitch * k(), 0, 0, edge};
        const auto layer = prKitLayer(kit, stack, {.key = prHashString(sv("phone-back-layer"), 0)}, over);
        // Icon only: Prax has no accessibility label to give it ("Back"; docs/ios.md, For Prax).
        const auto back = prKitButton(kit, layer, {.key = prHashString(sv("phone-back-button"), 0),
                                                   .icon = PrStudioIconKind_ChevronLeft},
                                      {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Lg});
        view.phoneBackButton = back;
        if (!asking && prKitActivated(kit, back)) view.phoneMenu = true;
    }

    // The title as shown: the whole title while it fits the room the last layout gave it; else as many of its
    // characters as fit, then an ellipsis, measured from the last layout (the next one checks it again).
    void fitPhoneTitle(const std::string& title, PrLayoutNode shownNode) {
        // Narrow strings are UTF-8 (MSVC needs /utf-8, CMakeLists.txt): the ellipsis is three bytes, not 0x85.
        static_assert(std::string_view("\u2026") == std::string_view("\xe2\x80\xa6"), "narrow strings are UTF-8");
        view.phoneTitleFitting = false;
        if (title != view.phoneTitleFull) {
            view.phoneTitleFull = title;
            view.phoneTitleShown = title;
            return;
        }
        auto width = [&](PrLayoutNode node) {
            if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return 0.f;
            const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Layout));
            return std::max(0.f, r.right - r.left);
        };
        const float shown = width(shownNode);
        float room = width(view.phoneTitleRoom);
        if (room <= 0 || shown <= 0) return;
        room -= 2 * (0.5f * kLinePitch * k() + 2.2f * kLinePitch * k());
        if (shown <= room + 0.5f || view.phoneTitleShown.size() <= 1) return;
        // Characters (UTF-8 lead bytes) in what is shown, less the ellipsis: keep the share that fits, then one fewer.
        const std::string& now = view.phoneTitleShown;
        const bool ellipsis = now.size() >= 3 && now.compare(now.size() - 3, 3, "\u2026") == 0;
        const std::string body = ellipsis ? now.substr(0, now.size() - 3) : now;
        std::size_t chars = 0;
        for (unsigned char c : body) chars += (c & 0xC0) != 0x80;
        std::size_t keep = std::size_t(float(chars) * room / shown);
        keep = keep > 1 ? keep - 1 : 1;
        std::size_t at = 0, seen = 0;
        while (at < body.size()) {
            if ((static_cast<unsigned char>(body[at]) & 0xC0) != 0x80 && seen++ == keep) break;
            ++at;
        }
        std::string cut = body.substr(0, at);
        while (!cut.empty() && cut.back() == ' ') cut.pop_back();
        view.phoneTitleShown = cut + "\u2026";
        view.phoneTitleFitting = view.phoneTitleShown != now;
    }

    // The limit offer (window.star limit_choice: "Out of Fable. ..."): its choices are the selection dialog (selectionCard;
    // 2026-12-05, its buttons went with every modal's), the caption its heading and each choice a row (its own chord in
    // its words, as the policy names it: Glenn, 2026-12-02, "i have no idea about the at a limit ones"). Up and Down step
    // the lit row, wrapping; Enter or a press picks it, and the chords still pick theirs; Escape closes the dialog with
    // nothing chosen, leaving the caption alone above the transcript, where the chords still work. With no choice to
    // make (reconnecting, or none available) the caption shows alone.
    void limitPanel(PrLayoutNode parent) {
        const auto& app = view.windowApp;
        if (!app.limitOffer.request) return;
        std::vector<std::pair<std::string, std::string>> choices;   // (choice, row text)
        const auto option = [&](const char* choice, const std::string& target, const std::string& title) {
            if (target.empty() || title.empty() || app.limitOffer.waiting || !app.limitOffer.connected) return;
            choices.push_back({choice, title});
        };
        option("account", app.limitOffer.account, app.limitAccountLabel);
        option("model", app.limitOffer.model, app.limitModelLabel);
        const bool dialog = !choices.empty() && !asking && !view.accountPicker && view.limitDismissed != app.limitOffer;
        if (!dialog) {
            const auto card = element(element(parent, Part::Footer), Part::CaptionBubble);
            auto body = textStyle(PrKitTextRole_Body, kChatTone);
            body.wrap = PrKitWrap_Wrap;
            label(card, app.label, body);
            return;
        }
        if (view.limitLit != app.limitOffer) {
            view.limitLit = app.limitOffer;
            view.limitHighlight = 0;
        }
        view.limitHighlight = std::min(view.limitHighlight, choices.size() - 1);
        if (!view.limitShown) prKitSetOpen(kit, parent, true);
        std::vector<AccountItem> items{{app.label, "", false}};
        for (std::size_t i = 0; i < choices.size(); ++i)
            items.push_back({choices[i].second, "limit:" + choices[i].first, i == view.limitHighlight});
        const auto id = std::to_string(app.limitOffer.session) + "/" + std::to_string(app.limitOffer.request);
        const PrLayoutNode card = selectionCard(parent, "limit", prHashString(sv("limit/" + id), 0), items);
        if (card == kPrLayoutNodeNone) {
            // Prax's own dismissal (a press outside): closed, as Escape closes it.
            if (view.limitShown) view.limitDismissed = app.limitOffer;
            view.limitShown = false;
            return;
        }
        view.limitShown = true;
        limitDrawn_ = true;
        const auto& keys = view.windowApp.surface.keys;
        const auto count = choices.size();
        if (uiKey(card, keys.previous)) view.limitHighlight = (view.limitHighlight + count - 1) % count;
        if (uiKey(card, keys.next)) view.limitHighlight = (view.limitHighlight + 1) % count;
    }

    // A key binding fires on the physical press only (Glenn, 2026-12-04: "it really should be keyed only on PRESS"): a
    // held key's repeats (pr/ui.h prUiKeyRepeated, the platform's own flag: NSEvent isARepeat and the rest) are still
    // claimed by the node, so they reach nothing else, and do nothing. Typing and editing in a text field are the
    // field's, not a binding's, and repeat as ever.
    bool uiKey(PrLayoutNode node, std::string_view chord, bool capture = true) {
        PrAppKey key{};
        PrAppModifierFlags modifiers{};
        if (!uiChord(chord, key, modifiers)) return false;
        const bool keyed = capture ? prUiKeyCaptured(ui, node, key, modifiers) : prUiKeyPressed(ui, node, key, modifiers);
        return keyed && !prUiKeyRepeated(ui);
    }

    // Off macOS Command is Alt (style.h), and Prax's text area reads the Mac's Command as Super (pr/text_edit_command.h,
    // prTextEditCommandFromKey). Every other editing key reaches the area as mac mode has it (FrameHost::editKeyTaken,
    // edit_keys.h), but the copy and cut keys (ui_keys) are the prompt's own captures and pass as they came: so here,
    // when they hold Command and the selection holds no quote (`quoteSelected`, above), they are captured and handed to
    // the area as the same keys with Super in place of Command, which it reads, in their place in the order of events
    // (the next frame takes them). Paste is nexus's own (view.paste). With mac mode off the keys are Control's
    // (window.star _ui_keys), which the area reads as they come.
    void commandCopyAsSuper(PrLayoutNode box, bool quoteSelected) {
        if (quoteSelected || promptInactive() || view.prompt == kPrLayoutNodeNone || prUiFocus(ui) != view.prompt ||
                prUiTextEditIsComposing(ui, view.prompt)) return;
        const auto& keys = view.windowApp.surface.keys;
        for (const std::string_view chord : {std::string_view(keys.copy), std::string_view(keys.cut)}) {
            PrAppKey key{};
            PrAppModifierFlags modifiers{};
            if (chord.empty() || !uiChord(chord, key, modifiers) || (modifiers & style::kCommand) == 0) continue;
            if (!prUiKeyCaptured(ui, box, key, modifiers)) continue;
            const auto super = PrAppModifierFlags((modifiers & ~style::kCommand) | PrAppModifierFlag_Super);
            const PrAppEventKind kinds[] = {PrAppEventKind(PrAppEventKind_KeyDown), PrAppEventKind(PrAppEventKind_KeyUp)};
            for (const PrAppEventKind kind : kinds) {
                PrAppEvent e{};
                e.kind = kind;
                e.time = view.time;
                e.modifiers = super;
                e.keyboard.key = key;
                prUiPushEvent(ui, kPrUiViewportMain, &e);
            }
            prUiRequestFrame(ui);
        }
    }

    bool idleAnimation(double since) const {
        const auto& settings = look.transcriptStyle;
        return settings.idleAnimations && !prUiUserPreferences(ui).reducedMotion &&
            (!view.savingPower || settings.batteryAnimationIdleSeconds == 0 ||
             view.time - std::max(since, view.lastInput) < settings.batteryAnimationIdleSeconds);
    }

    PrColor highlight(unsigned color, float opacity, double since) {
        auto fill = faded(rgb(color), opacity);
        const auto display = prUiDisplay(ui);
        if (!idleAnimation(since) || look.transcriptStyle.highlightEnergy == 0)
            return fill;
        view.energyAnimating = true;
        const double age = std::max(0.0, view.time - since);
        const double phase = view.time * 6.283185307179586 / look.transcriptStyle.highlightSeconds;
        const double flash = std::exp(-age / look.transcriptStyle.flashSeconds);
        if (display.headroom <= 1) {
            fill.a = std::min(1.0f, opacity * float(1 + look.transcriptStyle.highlightEnergy *
                (look.ui.highlight_sdr_pulse * std::sin(phase) + look.ui.highlight_sdr_flash * flash)));
            return fill;
        }
        const double pulse = look.ui.highlight_hdr_floor + look.ui.highlight_hdr_pulse * std::cos(phase);
        const double lift = (pulse + look.ui.highlight_hdr_flash * flash) * look.transcriptStyle.highlightEnergy;
        // Quantize the linear-light gain to bound the number of interned paint records.
        const double gain = std::round(128 * (1 + lift * std::min(1.0f, (display.headroom - 1) * 4))) / 128;
        return linearGain(fill, gain);
    }

    // The shadows of a soft glow (Glenn, 2026-11-30: "Can you add some glow around the cursor, and the knight rider
    // bar"), written to `out` (room for two), and how many: box shadows in the light's own colour, a tight halo and a
    // wider bloom, `strength` (0 to 1) of the light reaching out about `reach` px, Gaussian. An outer box shadow paints
    // outside its node's border box and beneath its fill, and takes no room, so no edge of the node or of anything else
    // moves. The strength is quantized to 1/64, so the paint records stay bounded.
    static uint32_t glowShadows(PrLayoutShadow* out, PrColor color, double strength, float reach) {
        const double alpha = std::round(std::clamp(strength, 0.0, 1.0) * 64) / 64;
        if (alpha <= 0 || reach <= 0) return 0;
        out[0] = PrLayoutShadow{.blur = reach * 0.45f, .color = prColor16FromColor(faded(color, float(alpha * 0.7)))};
        out[1] = PrLayoutShadow{.blur = reach * 1.1f, .color = prColor16FromColor(faded(color, float(alpha * 0.55)))};
        return 2;
    }

    // A soft glow around `node` (glowShadows). `rim`, when given, is an inset shadow painted inside the node over its
    // fill (a lamp's coloured rim round its white core). `stack`, when not negative, puts the node in its parent's
    // stacking order at that level, so a brighter lamp's glow lies over a dimmer neighbour and never under it.
    void glowAround(PrLayoutNode node, PrColor color, double strength, float reach, const PrLayoutShadow* rim = nullptr,
            int stack = -1) {
        PrLayoutShadow list[3]{};
        uint32_t count = glowShadows(list, color, strength, reach);
        if (rim) list[count++] = *rim;
        if (!count && stack < 0) return;
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto& decorationGroup = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, decorationGroup);
        decoration.shadows = prLayoutShadowIntern(tree, list, count);
        decorationGroup = prLayoutDecorationStyleIntern(tree, &decoration);
        if (stack >= 0) {
            auto& boxGroup = record.groups[PrLayoutGroup_Box];
            auto box = prLayoutBoxStyleRecord(tree, boxGroup);
            if (box.position == PrLayoutPosition_Static) box.position = PrLayoutPosition_Relative;
            box.zIndexed = 1;
            boxGroup = prLayoutBoxStyleIntern(tree, &box);
            auto& effectGroup = record.groups[PrLayoutGroup_Effect];
            auto effect = prLayoutEffectStyleRecord(tree, effectGroup);
            effect.zIndex = stack;
            effectGroup = prLayoutEffectStyleIntern(tree, &effect);
        }
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    void selectorAction(const std::string& action) {
        if (!model.tab_count()) return;
        const auto active = model.active();
        // A key the policy binds to a selector's cancel backs out as Escape does, through the one path (dismissModal).
        if ((action == "picker:close" || action == "dismiss") && openModal(view) != nullptr) {
            dismissModal(view, ui);
            return;
        }
        if (action == "picker:model" || action == "picker:effort") {
            // Opened by `/model` or `/effort` typed alone, the command was the draft and goes; opened by its key
            // (model_effort_keys), the person's draft stays as it is, and comes back after the choice is applied.
            const auto& draft = model.tab(active).draft;
            const auto first = draft.find_first_not_of(" \t\r\n");
            const auto last = draft.find_last_not_of(" \t\r\n");
            const std::string_view typed = first == std::string::npos ? std::string_view() :
                std::string_view(draft).substr(first, last - first + 1);
            view.choiceKind = action.substr(7);
            view.choiceTab = model.tab(active).id;
            view.choiceValue.clear();
            if (typed == "/model" || typed == "/effort")
                model.set_draft(active, {});
        } else if (action == "picker:close") {
            if (view.choiceKind == "load") view.archived.close();
            view.choiceKind.clear();
            view.choiceValue.clear();
        } else if (action.starts_with("point:") && !view.choiceKind.empty()) {
            view.choiceValue = action.substr(6);
            // Command-L's list: its highlight follows, so the next page is asked when it reaches the last row held.
            if (view.choiceKind == "load")
                for (std::size_t i = 0; i < view.archived.rows.size(); ++i)
                    if (std::to_string(view.archived.rows[i].id) == view.choiceValue) view.archived.highlight = i;
        } else if (action.starts_with("choose:") && view.choiceKind == "load") {
            // Command-L's pick: the load of that session (View::loadSession), the list gone.
            view.chirp(view.windowApp.surface.confirmChirp);
            const std::string id = action.substr(std::string_view("choose:").size());
            view.archived.close();
            view.choiceKind.clear();
            view.choiceValue.clear();
            std::uint64_t session = 0;
            const auto parsed = std::from_chars(id.data(), id.data() + id.size(), session);
            if (parsed.ec == std::errc{} && session != 0 && view.loadSession) view.loadSession(session);
        } else if (action.starts_with("choose:") && !view.choiceKind.empty()) {
            view.chirp(view.windowApp.surface.confirmChirp);
            const std::string kept = model.tab(active).draft;
            model.set_draft(active, "/" + view.choiceKind + " " + action.substr(std::string_view("choose:").size()));
            view.choiceKind.clear();
            view.choiceValue.clear();
            updateApplication();
            promptKey(active, "Enter");
            // The choice went as its command; the draft the person had typed before the key comes back.
            if (!kept.empty() && model.tab(active).draft.empty())
                model.set_draft(active, kept);
        } else if (action.starts_with("vault:") && asking != nullptr && asking->page == VaultPage::Names) {
            // A name picked in the vault's list (secretDialog): its entry opens.
            const std::string picked = action.substr(6);
            modalCue(view, true);
            view.secrets->openVault("show", picked);
        } else if (action.starts_with("limit:")) {
            // A choice picked in the limit offer (limitPanel): it goes, and the card with it, in this round.
            const auto& offer = view.windowApp.limitOffer;
            if (!view.accountPicker && view.displayedLimit == offer && view.resolveLimit) {
                modalCue(view, true);
                view.resolveLimit(offer, action.substr(6));
                updateApplication();    // the card goes in this round: the choice is made (window.star)
            }
        } else if (action.starts_with("signed:") && view.accounts.dialog == AccountMenuView::Dialog::Account) {
            // A row picked in the signed-in accounts dialog (accountDialog): the sign-in row opens /account's card,
            // another account is switched to, and the current one closes it with nothing changed.
            const std::size_t row = std::stoul(action.substr(7));
            auto& menu = view.accounts;
            if (row >= menu.dialogRows.size()) return;
            const AccountMenuRow chosen = menu.dialogRows[row];
            menu.dialog = AccountMenuView::Dialog::None;
            if (chosen.signIn) {
                openAccountDialog(view, AccountMenuView::Dialog::Select);
            } else if (!chosen.current && view.switchAccount) {
                modalCue(view, true);           // the modals' one accept cue
                view.switchAccount(chosen.account);
            }
        } else if (action.starts_with("login:") && view.accounts.slotPicker()) {
            view.accounts.dialog = AccountMenuView::Dialog::None;
            if (view.selectAccount) view.selectAccount(action.substr(6));
        } else if (action.starts_with("switch:") && view.switchAccount) {
            view.switchAccount(action.substr(7));
        } else if (view.accountAction) {
            view.accountAction(action);
        }
    }

    void dimBackdrop(PrLayoutNode node) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto& group = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, group);
        decoration.background = prColor16FromColor(faded(rgb(0), look.messageCard.backdropOpacity));
        group = prLayoutDecorationStyleIntern(tree, &decoration);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // The look of every card that takes all input, whole window or its tab (Glenn, 2026-12-02: "Please do a pulsing
    // orange thick outline, like the cursor OK?" / "This indicates full modal."; "or that should have the same
    // treatment?" / "(modal including tabs)"): a solid outline, transcript_style.modal_outline_width points, inside the
    // card's edge so its size does not change, in the prompt caret's lamp (promptLamp: its colour and its pulse, so the two
    // breathe together). Reduced motion holds it lit, and so does `still` (the Disconnected card's: it never blinks). 0
    // wide draws none.
    void modalOutline(PrLayoutNode card, bool still = false) {
        if (card == kPrLayoutNodeNone || look.transcriptStyle.modalOutlineWidth <= 0) return;
        // Its own, slower breath (Glenn, 2026-12-02: "make the nexus help thick outline pulse MUCH slower" / "maybe
        // 5X"): the caret's pulse, transcript_style.modal_pulse_slowdown times longer.
        const bool animate = idleAnimation(view.lastInput) && !view.stillModalOutline && !still;
        view.energyAnimating |= animate;
        PipPulse pulse = pipPulse();
        pulse.seconds *= std::max(1.0f, look.transcriptStyle.modalPulseSlowdown);
        const auto level = uint8_t(std::lround((animate ? pulse.opposite(view.time) : 1.0) * 255));
        const auto peak = uint16_t(std::lround(std::clamp(prUiDisplay(ui).headroom, 1.0f, look.transcriptStyle.scannerPeak) * 64));
        const auto lamp = scannerLamp(look, level, peak, 255, look.prompt.caretInk);
        // Prax paints an outline with its box, so anything inside the card painted after the card (a dialog's title
        // bar, a selector's face) would cover an outline on the card itself. The outline is a box of its own over the
        // whole card: absolute at the card's edges, with the card's corners, stacked above everything in it, and
        // never the pointer's target. The card is its containing block (positioned in place if it was not).
        auto cardRecord = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, card));
        auto cardBox = prLayoutBoxStyleRecord(tree, cardRecord.groups[PrLayoutGroup_Box]);
        if (cardBox.position == PrLayoutPosition_Static) {
            cardBox.position = PrLayoutPosition_Relative;
            cardRecord.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &cardBox);
            prLayoutTreeFrameSetStyle(tree, card, prLayoutStyleIntern(tree, &cardRecord));
        }
        auto cardDecoration = prLayoutDecorationStyleRecord(tree, cardRecord.groups[PrLayoutGroup_Decoration]);
        // A modal is never square (Glenn, 2026-12-04: "Always rounded rectangle dialog. not square."): a card that
        // came square is rounded here, before the outline takes its corners.
        if (square(card)) {
            roundCard(card);
            cardRecord = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, card));
            cardDecoration = prLayoutDecorationStyleRecord(tree, cardRecord.groups[PrLayoutGroup_Decoration]);
        }
        auto box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Block;
        box.position = PrLayoutPosition_Absolute;
        // At the card's outer edge: an absolute box is placed in its containing block's padding box, so past the
        // card's border (the dialogs' hairline) by its width.
        for (int side = 0; side < PrRectSide_Count; ++side)
            box.inset[side] = px(cardDecoration.borderStyle[side] == PrDrawBorderStyle_None ? 0.0f :
                -prLayoutUnitToPx(cardBox.border[side]));
        box.zIndexed = 1;
        auto decoration = prLayoutDecorationStyleDefault();
        std::copy(std::begin(cardDecoration.radii), std::end(cardDecoration.radii), std::begin(decoration.radii));
        decoration.outlineStyle = PrDrawBorderStyle_Solid;
        decoration.outlineColor = prColor16FromColor(lamp.body);
        decoration.outlineWidth = prLayoutUnitFromPx(look.transcriptStyle.modalOutlineWidth * k());
        decoration.outlineOffset = -decoration.outlineWidth;
        auto hit = prLayoutColorStyleDefault();
        hit.pointerEvents = PrLayoutPointerEvents_None;
        auto effect = prLayoutEffectStyleDefault();
        effect.zIndex = kModalOutlineLevel;
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &hit);
        record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(tree, &effect);
        const auto outline = prUiElement(ui, card, prHashString(sv("modal-outline"), 0), prLayoutStyleIntern(tree, &record), 0);
        view.modalOutlineDrawn = {outline, look.transcriptStyle.modalOutlineWidth * k(), lamp.body, level};
    }

    // Prax places an embedded dialog immediately after its input-blocking cover in the overlay.
    void dimDialogBackdrop(PrLayoutNode body) {
        if (body == kPrLayoutNodeNone || prUiNodeViewport(ui, body) != kPrUiViewportMain) return;
        const auto overlay = prUiOverlay(ui);
        auto portal = body;
        while (portal != kPrLayoutNodeNone && prLayoutNodeParent(tree, portal) != overlay)
            portal = prLayoutNodeParent(tree, portal);
        if (portal != kPrLayoutNodeNone) {
            const auto cover = prLayoutNodePreviousSibling(tree, portal);
            if (cover != kPrLayoutNodeNone) dimBackdrop(cover);
        }
    }

    // A selector card as a modal's content (Prax's modal puts it in the window's middle): the /account card's look
    // (Part::SelectorCard: its fill, corners and type), `widthEm` body-font units wide and never wider than the window
    // leaves, with the pulsing orange modal outline (modalOutline). With `face`, the card's face is its background
    // (SelectorBackground: past the card's own box by message_card's extensions), as /account draws it, and the outline
    // goes on the face, or the face would cover it (Glenn, 2026-12-03: "Please give the select and login pages the
    // golden outline treatment"); without, the card is its own face, the same padding all round (the ask card).
    void selectorModalCard(PrLayoutNode card, float widthEm, bool face) {
        auto record = prLayoutStyleRecord(tree, style(ui, look, Part::SelectorCard));
        auto& group = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, group);
        // A modal owns a separate viewport: resolve the card's percentage against the window, not itself.
        const float side = face ? look.messageCard.sideExtension : 0.0f;
        const float width = std::min(widthEm * look.ui.body_size * k(),
            face ? view.extent.x / (1 + 2 * side / 100) : view.extent.x - 2 * look.ui.dialog_margin * k());
        box.width = box.maxWidth = px(std::max(0.0f, width));
        if (!face) padding(box, look.ui.bubble_padding_y * k(), look.ui.bubble_padding_x * k(),
                           look.ui.bubble_padding_y * k(), look.ui.bubble_padding_x * k());
        group = prLayoutBoxStyleIntern(tree, &box);
        prLayoutTreeFrameSetStyle(tree, card, prLayoutStyleIntern(tree, &record));
        modalOutline(face ? element(card, Part::SelectorBackground) : card);
    }

    void accountSelector(PrLayoutNode parent, const std::vector<AccountItem>& items, bool modal = false) {
        if (items.empty()) return;
        // In the window's middle (popupLayer), or, as a modal's content, where Prax's modal puts it.
        const auto layer = modal ? parent : popupLayer(true);
        const auto card = modal ? parent : element(layer, Part::SelectorCard);
        if (!modal) popupShown("account_selector", card);
        if (!modal) {
            // The strip stays clear (docs/policy.md: "The tab strip stays available while a selector is open"): the card
            // and the background that extends past it by vertical_extension at each end are no taller than the window
            // less the strip twice, so a tall menu centred in the whole window never reaches up over the tabs.
            const float header = std::min(view.headerHeight, view.extent.y / 2);
            const float band = std::max(0.0f, view.extent.y - 2 * header);
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, card));
            auto& group = record.groups[PrLayoutGroup_Box];
            auto box = prLayoutBoxStyleRecord(tree, group);
            box.maxHeight = px(band / (1 + 2 * look.messageCard.verticalExtension / 100));
            group = prLayoutBoxStyleIntern(tree, &box);
            prLayoutTreeFrameSetStyle(tree, card, prLayoutStyleIntern(tree, &record));
        }
        view.accountMenu = card;
        // The card's face is its background (SelectorBackground: the fill and the corner, past the card's own box by
        // message_card's extensions), painted over the card's own box; so the modal outline goes on the face, or the
        // face would cover it (Glenn, 2026-12-03: "Please give the select and login pages the golden outline
        // treatment"). Every selector: /account's modal, the signed-out selector, and the model, effort and AI choices.
        if (modal) selectorModalCard(card, look.messageCard.selectorWidthEm, true);
        else modalOutline(element(card, Part::SelectorBackground));
        const float lineHeight = kit->theme.types[PrKitTextRole_Body].lineHeight;
        bool afterHeading = false;
        // More choices than fit (message_card.visible_rows): the rows scroll, the first shown moved only as far as keeps
        // the highlighted one in sight.
        std::size_t choices = 0, selectedChoice = 0;
        for (const auto& item : items) {
            if (item.action.empty()) continue;
            if (item.selected) selectedChoice = choices;
            ++choices;
        }
        const std::size_t shownRows = std::max<std::size_t>(1, std::size_t(look.messageCard.visibleRows));
        auto& top = view.selectorTop;
        if (choices <= shownRows) top = 0;
        else {
            if (selectedChoice < top) top = selectedChoice;
            if (selectedChoice >= top + shownRows) top = selectedChoice + 1 - shownRows;
            top = std::min(top, choices - shownRows);
        }
        std::size_t choice = 0;
        for (const auto& item : items) {
            if (!item.action.empty()) {
                const std::size_t at = choice++;
                if (at < top || at >= top + shownRows) continue;
            }
            if (item.action.empty()) {
                label(card, item.text, textStyle(PrKitTextRole_Display, PrKitTone_Inverse, PrKitTextAlign_Center));
                afterHeading = true;
                continue;
            }
            const auto row = prKitButton(kit, card, {.key = prHashString(sv(item.action), 0)},
                                         {.variant = PrKitButtonVariant_Ghost});
            PrKitPlace place{};
            place.height = prKitPx(lineHeight * look.messageCard.rowHeight);
            if (afterHeading) place.margin.top = look.messageCard.headingGap * lineHeight;
            else if (!view.accountRows.empty()) place.margin.top = look.messageCard.rowGap * lineHeight;
            afterHeading = false;
            place.align = PrKitAlign_Stretch;
            prKitPlace(kit, row, place);
            const auto email = label(row, item.text, textStyle(static_cast<PrKitTextRole>(item.selected ? PrKitTextRole_Strong : kAccountRole), PrKitTone_Inverse, PrKitTextAlign_Center));
            view.accountRows.push_back(row);
            if (item.selected) {
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, row));
                auto& group = record.groups[PrLayoutGroup_Decoration];
                auto decoration = prLayoutDecorationStyleRecord(tree, group);
                if (view.energyAccount != item.action) {
                    if (view.dialogVisible && !view.energyAccount.empty())
                        view.chirp(view.windowApp.surface.stepChirp);
                    view.accountEnergyTime = view.time;
                    view.energyAccount = item.action;
                }
                decoration.background = prColor16FromColor(highlight(look.messageCard.selectedFill, look.messageCard.selectedOpacity, view.accountEnergyTime));
                decoration.outlineWidth = prLayoutUnitFromPx(0);
                radius(decoration, look.messageCard.selectedRadius * k());
                group = prLayoutDecorationStyleIntern(tree, &decoration);
                prLayoutTreeFrameSetStyle(tree, row, prLayoutStyleIntern(tree, &record));
                auto emailStyle = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, email));
                auto& colors = emailStyle.groups[PrLayoutGroup_Color];
                auto ink = prLayoutColorStyleRecord(tree, colors);
                ink.color = prColor16FromColor(rgb(look.messageCard.selectedInk));
                colors = prLayoutColorStyleIntern(tree, &ink);
                prLayoutTreeFrameSetStyle(tree, email, prLayoutStyleIntern(tree, &emailStyle));
                if (prUiFocus(ui) != row) {
                    prUiSetFocus(ui, row);
                    view.lastHighlightedAccount = item.action;
                }
            }
            if (prKitActivated(kit, row)) selectorAction(item.action);
        }
    }

    // The sign-in card and the account card carry no status text: no "Signing in to ...", no "did not finish", no
    // reason a sign-in failed (Glenn, 2026-12-01: "Stop showing me status text in the popup"). The row being signed in
    // is the highlighted one (AccountPicker), and the card goes when the login is there.

    void accountPanel(PrLayoutNode parent) {
        // While a value is asked (the sign-in code, a secret) the ask card stands alone: the selector and the sign-in
        // card go in the round it comes (Glenn, 2026-12-03: "you actually HIDE the select/sign in dialog, then
        // immediately show this as a full model").
        if (view.accounts.slotPicker() || asking != nullptr) return;
        const auto& selected = view.windowApp.signInAccount;
        if (view.windowApp.surface.items && !asking) {
            accountSelector(parent, *view.windowApp.surface.items);
            return;
        }
        if (selected.name.empty()) return;
        // The row keeps its room above the prompt; the card stands in the window's middle (popupLayer).
        element(parent, Part::ActionRow);
        const auto button = prKitButton(kit, popupLayer(false), {.key = prHashString(sv("sign-in-action"), 0)}, {});
        popupShown("sign_in", button);
        const auto appearance = prUiFocus(ui) == button || prUiIsHovered(ui, button) ?
            Part::FocusedCard : Part::MessageCard;
        prLayoutTreeFrameSetStyle(tree, button, style(ui, look, appearance));
        modalOutline(button);   // the login card takes the tab's input: the modal outline (Glenn, 2026-12-03)
        auto large = textStyle(PrKitTextRole_Display, PrKitTone_Inverse, PrKitTextAlign_Center);
        large.wrap = PrKitWrap_Wrap;
        label(button, uiFormat(look.words.sign_in_action, {{"account", selected.label.empty() ? selected.name : selected.label}}), large);
        if (!selected.email.empty()) {
            const auto email = label(button, selected.email, large);
            // Keep the Kit label's typography and wrapping. Its color belongs only to this address.
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, email));
            auto ink = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
            ink.color = prColor16FromColor(rgb(look.messageCard.emailInk));
            record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &ink);
            prLayoutTreeFrameSetStyle(tree, email, prLayoutStyleIntern(tree, &record));
        }
        label(button, look.words.sign_in_hint, textStyle(PrKitTextRole_BodySmall, PrKitTone_Inverse, PrKitTextAlign_Center));
        if (prKitActivated(kit, button) && view.activateSignIn)
            view.activateSignIn();
    }

    // A box's frame in the tray's look: a fill, a hairline outline and rounded corners, clipped to them.
    void trayFrame(PrLayoutNode node, unsigned fill, unsigned outline, float cornerPx, float outlinePx) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto& group = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, group);
        decoration.background = prColor16FromColor(rgb(fill));
        decoration.outlineStyle = PrDrawBorderStyle_Solid;
        decoration.outlineColor = prColor16FromColor(rgb(outline));
        decoration.outlineWidth = prLayoutUnitFromPx(outlinePx);
        decoration.outlineOffset = -decoration.outlineWidth;
        radius(decoration, cornerPx);
        group = prLayoutDecorationStyleIntern(tree, &decoration);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // The one spacing around the pending attachments: between the output card and their row, between the row and the
    // prompt, and between two stamps across and down. It is the gap the window already keeps between the output card
    // and the prompt (footer_padding), more than double the 6 points the row once had above the prompt (Glenn,
    // 2026-12-03: "verticla gap shoudl be at least double this.").
    float attachmentSpacing() const { return look.ui.footer_padding * k(); }

    // An image bubble's corner: the text bubbles' radius (transcript_style.radius), never more than a quarter of the
    // image's shorter side, so a small image keeps its corners and never becomes a circle.
    float attachmentCorner(float width, float height) const {
        return std::min(look.transcriptStyle.radius * k(), std::min(width, height) / 4);
    }

    // A box's corners rounded to `cornerPx` and what it holds clipped to them, with no fill and no outline: an image
    // that is its own bubble (Glenn, 2026-12-03: "Just make the image the bubble (no grey). rounded edges are good.").
    void roundedClip(PrLayoutNode node, float cornerPx) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto& group = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, group);
        radius(decoration, cornerPx);
        group = prLayoutDecorationStyleIntern(tree, &decoration);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // The active tab's pending attachments (View::attachments), above the prompt's box, in one row in paste order: a
    // postage-stamp thumbnail for an image, an abstract document glyph for any other file, a dotted glyph while it
    // loads, a warning glyph when it failed. An image is its own bubble, its corners rounded (attachmentCorner), with
    // nothing around it; a glyph keeps its own small frame. The row starts on the prompt's left edge, the edge the
    // output card shares, and stands one attachmentSpacing from the card above and from the prompt below, the same
    // spacing between stamps and, when the row wraps, between rows (Glenn, 2026-12-03: "align with the left of the
    // prompt and output windows.", "add a nice spacing vertically between it and the prompt/output windows
    // below/above", "same spacing if i paste a second image, it goes to the right."). Up to
    // ui_style.attachment_stamp_stack of them show, the newest; a count says how many more there are. No name and no
    // size is shown (Glenn, 2026-11-29), so a failure alone says why, in a line under the row. A click on a stamp does
    // nothing (Glenn, 2026-12-03: "eh... clicking on it removed it. please don't do that."): the clear-prompt key
    // (WindowCommand::ClearComposer) takes them all, and ui_keys.remove_attachment at the prompt's start the newest.
    void attachmentStrip(PrLayoutNode footer, std::size_t tabId) {
        view.attachmentTray = kPrLayoutNodeNone;
        if (view.attachments == nullptr) return;
        for (auto it = view.trayStamps.begin(); it != view.trayStamps.end();) {
            if (view.attachments->find(it->first) != nullptr) {
                ++it;
                continue;
            }
            it = view.trayStamps.erase(it);
        }
        const auto list = view.attachments->of(tabId);
        if (list.empty()) return;
        const float s = k();
        const float size = look.ui.attachment_stamp_size * s;
        const float spacing = attachmentSpacing();
        const std::size_t room = std::max<std::size_t>(1, std::size_t(look.ui.attachment_stamp_stack));
        const std::size_t from = list.size() > room ? list.size() - room : 0;
        const float corner = attachmentCorner(size, size);
        PrKitBoxStyle trayStyle{};
        trayStyle.direction = PrKitDirection_Row;
        trayStyle.align = PrKitAlign_Center;
        trayStyle.wrap = true;
        trayStyle.gap = spacing;
        // As wide as the prompt's box and centred as it is, so the row starts on the prompt's left edge.
        trayStyle.place.width = prKitPercent(look.prompt.width);
        trayStyle.place.flex = PrKitFlex_Fixed;
        trayStyle.place.margin.bottom = spacing;
        const auto tray = prKitBox(kit, footer, {.key = prHashString(sv("attachment-tray"), 0)}, trayStyle);
        view.attachmentTray = tray;
        for (std::size_t i = from; i < list.size(); ++i) {
            const auto* a = list[i];
            PrKitBoxStyle stampStyle{};
            stampStyle.direction = PrKitDirection_Column;
            stampStyle.justify = PrKitJustify_Center;
            stampStyle.align = PrKitAlign_Center;
            stampStyle.overflow = PrKitOverflow_Clip;
            stampStyle.place.width = stampStyle.place.height = prKitPx(size);
            stampStyle.place.flex = PrKitFlex_Fixed;
            const auto stamp = prKitBox(kit, tray, {.key = prHashString(sv("attachment-stamp"), a->id)}, stampStyle);
            PrStudioIconKind glyph = PrStudioIconKind_Script;
            PrKitTone tone = PrKitTone_Secondary;
            if (a->state == AttachmentState::Loading) {
                glyph = PrStudioIconKind_More;
                tone = PrKitTone_Faint;
            } else if (a->state == AttachmentState::Failed) {
                glyph = PrStudioIconKind_Alert;
                tone = PrKitTone_Danger;
            } else {
                auto& held = view.trayStamps[a->id];
                if (!held.decided) {
                    held.decided = true;
                    std::string why;
                    held.image = a->bytes && checkImage(*a->bytes, &held.facts, &why) && held.facts.width != 0 && held.facts.height != 0;
                }
                // An image's thumbnail once its picture has loaded, off the frame thread (PictureLoads); the dotted
                // glyph until then, as while its bytes load.
                const PictureState shown = held.image ? openPicture(held.picture, a->bytes) : PictureState::Failed;
                if (shown == PictureState::Ready) {
                    PrKitImageStyle image{.fit = PrKitImageFit_Cover};
                    image.place.width = image.place.height = prKitPx(size);
                    image.place.flex = PrKitFlex_Fixed;
                    prKitImage(kit, stamp, {.key = prHashString(sv("attachment-image"), a->id), .image = held.picture->source}, image);
                    glyph = PrStudioIconKind_None;
                } else if (shown == PictureState::Loading) {
                    glyph = PrStudioIconKind_More;
                    tone = PrKitTone_Faint;
                }
            }
            if (glyph == PrStudioIconKind_None) {
                roundedClip(stamp, corner);
            } else {
                trayFrame(stamp, look.prompt.fill, look.prompt.border, corner, look.ui.output_border_width * s);
                prKitIcon(kit, stamp, PrKitIcon{.key = 0, .icon = glyph}, PrKitIconStyle{.size = size / 2, .tone = tone, ._pad = {}});
            }
        }
        if (from > 0)
            label(tray, uiFormat(look.words.attachment_more, {{"count", std::to_string(from)}}),
                textStyle(PrKitTextRole_Meta, kStatusTone));
        for (const auto* a : list) {
            if (a->state != AttachmentState::Failed) continue;
            auto appearance = textStyle(PrKitTextRole_BodySmall, PrKitTone_Danger);
            appearance.wrap = PrKitWrap_Wrap;
            const auto line = label(footer, uiFormat(look.words.attachment_failed, {{"reason", a->error}}), appearance);
            PrKitPlace place{};
            place.width = prKitPercent(look.prompt.width);
            place.margin.bottom = spacing;
            prKitPlace(kit, line, place);
        }
    }

    // The phone prompt's microphone (docs/voice.md), inside the prompt's rounded box at its right end: plain
    // dictation into the prompt, as the words form; the person edits and sends. Stop while it listens.
    void promptMic(PrLayoutNode box) {
        view.promptMic = kPrLayoutNodeNone;
        if (!view.voice || !view.windowApp.surface.voiceMic || view.phoneMenu || pickerInput) return;
        const auto& voice = *view.voice;
        const auto mic = prKitButton(kit, box, {.key = prHashString(sv("prompt-mic"), 0),
                                                .icon = PrStudioIconKind(voice.listening ? PrStudioIconKind_Stop : PrStudioIconKind_Audio),
                                                .selected = voice.listening || voice.asking},
                                     {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Md});
        PrKitPlace place{};
        place.flex = PrKitFlex_Fixed;
        place.margin.bottom = std::max(0.f, (oneLineArea(k(), look.ui.line_pitch) - 1.3f * kU * k()) / 2);
        prKitPlace(kit, mic, place);
        view.promptMic = mic;
        if (!asking && prKitActivated(kit, mic) && voice.press) voice.press();
    }

    // Takes the kit text area's own frame off: the kit draws a text area with a square frame (3 px corners), a border in
    // the accent while focused and a focus ring, and offers no option to round it, quiet it or leave it out (the bare
    // style is not honoured by text areas), so the prompt's rounded box draws the frame and the area's decoration is
    // the default: no fill, no border, no ring. Its box (rows, padding, scrolling) and all its editing stay the kit's.
    // The public way would be PrKitFieldStyle.bare, which prKitTextArea ignores (kit_input.cpp prKitTextArea sets no
    // PartFlag_Bare): a request for Prax.
    void frameless(PrLayoutNode area) {
        PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, area));
        record.groups[PrLayoutGroup_Decoration] = 0;
        auto& group = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, group);
        box.padding[PrRectSide_Left] = px(0);
        box.border[PrRectSide_Left] = prLayoutUnitFromPx(0);
        group = prLayoutBoxStyleIntern(tree, &box);
        prLayoutTreeFrameSetStyle(tree, area, prLayoutStyleIntern(tree, &record));
    }

    // The kit's id of a tab: its Tab::id plus one, since the kit's ids are nonzero.
    static uint64_t kitId(const Tab& tab) {
        return uint64_t(tab.id) + 1;
    }

    // Copies the model's tabs at positions `first` to `end` less one, their order and the selection, into the kit's tabs
    // of their strip. The kit selects a tab in every strip that holds one, and has no strip with none selected
    // (kit_choice.h PrKitTabs; kit_choice.cpp prKitTabsInsert 640-647, prKitTabsRemove 649-659): so each strip also
    // holds kNoTab, last, which no round declares, and which is selected while the active tab stands in the other
    // strip, so that only the active tab shows as selected. A request for Prax: a strip with no selected tab.
    void syncTabs(PrKitTabs* tabs, std::size_t first, std::size_t end) {
        const auto count = end - first;
        const auto activeIndex = model.active();
        const auto selection = activeIndex >= first && activeIndex < end ? kitId(model.tab(activeIndex)) : kNoTab;
        if (prKitTabsCount(tabs) == count + 1 && prKitTabsAt(tabs, uint32_t(count)) == kNoTab) {
            std::size_t same = 0;
            while (same < count && prKitTabsAt(tabs, uint32_t(same)) == kitId(model.tab(first + same)))
                ++same;
            if (same == count) {
                prKitTabsSelect(tabs, selection);
                return;
            }
        }
        for (uint32_t j = prKitTabsCount(tabs); j-- > 0;) {
            const uint64_t id = prKitTabsAt(tabs, j);
            bool held = id == kNoTab;
            for (std::size_t i = first; i < end && !held; ++i)
                held = kitId(model.tab(i)) == id;
            if (!held)
                prKitTabsRemove(tabs, id);
        }
        for (std::size_t i = first; i < end; ++i) {
            const uint32_t at = uint32_t(i - first);
            const uint64_t id = kitId(model.tab(i));
            if (prKitTabsAt(tabs, at) == id)
                continue;
            if (prKitTabsIndex(tabs, id) == prKitTabsCount(tabs))
                prKitTabsInsert(tabs, id, at);
            else
                prKitTabsMove(tabs, tabs, id, at);
        }
        if (prKitTabsIndex(tabs, kNoTab) == prKitTabsCount(tabs))
            prKitTabsInsert(tabs, kNoTab, uint32_t(end - first));
        prKitTabsSelect(tabs, selection);
    }

    // A drop within a strip is applied by the kit as the strip is declared, and is not reported (kit_choice.cpp
    // prKitTabStrip 738-746; prKitTabMoved reports only moves between strips): it is read back here from the kit's
    // order, and made through the model's move_tab. The model refuses a move across zones (a terminal among the
    // AIs, or an AI among the terminals: the kit has no way to keep its caret out of another zone, and no per-tab
    // drop limit), and the kit's tabs are then put back as the model has them, as they are after an accepted move too,
    // so that the drop leaves the active tab as it was. A request for Prax: a report of a move within a strip, and a
    // per-tab drop limit.
    void mirrorMove(PrKitTabs* tabs, std::size_t first, std::size_t end) {
        std::vector<uint64_t> shown;
        for (uint32_t j = 0; j < prKitTabsCount(tabs); ++j) {
            if (prKitTabsAt(tabs, j) != kNoTab)
                shown.push_back(prKitTabsAt(tabs, j));
        }
        const std::size_t n = end - first;
        if (shown.size() != n)
            return;
        std::size_t lo = 0;
        while (lo < n && shown[lo] == kitId(model.tab(first + lo)))
            ++lo;
        if (lo == n) {
            syncTabs(tabs, first, end);
            return;
        }
        std::size_t hi = n - 1;
        while (shown[hi] == kitId(model.tab(first + hi)))
            --hi;
        // One tab moved: from the last differing place to the first, or from the first to the last.
        std::size_t from = hi;
        std::size_t to = lo;
        if (shown[lo] != kitId(model.tab(first + hi))) {
            from = lo;
            to = hi;
        }
        if (model.move_tab(first + from, first + to) && view.moved)
            view.moved();
        syncTabs(tabs, first, end);
    }

    // One of the kit's tab strips, holding the tabs at positions `first` to `end` less one; reorderable or not. In a
    // reorderable strip, a tab pressed and dragged past the kit's threshold is carried, an accent caret marks where it
    // will land, Escape cancels it, and the drop is made through the model (mirrorMove). A press released before the
    // threshold is a click that selects the tab. Each tab is keyed by its Tab::id, so its node (focus, pointer state)
    // goes with it when it moves.
    // The tabs' nodes by position, as the strips declared them this round.
    struct Drop { uint64_t id = 0; std::string group{}; std::size_t slot = 0; };
    Drop drop{};
    // The secret request the dialog shows this round, or null (read once, before the keys are claimed).
    const SecretAsk* asking = nullptr;

    // The account control fits beneath the AI title. Only the popover floats outside the strip.
    void accountDropdown(PrLayoutNode title, const std::string& current) {
        view.accountAnchor = prKitButton(kit, title, {.key = prHashString(sv("account"), 0)},
                                        {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
        PrKitPlace size{};
        size.height = prKitPx(kit->theme.types[PrKitTextRole_Meta].lineHeight + look.ui.account_anchor_extra_height * k());
        prKitPlace(kit, view.accountAnchor, size);
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, view.accountAnchor));
        auto& group = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, group);
        decoration.background = prColor16FromColor(rgb(look.transcriptStyle.fill));
        group = prLayoutDecorationStyleIntern(tree, &decoration);
        prLayoutTreeFrameSetStyle(tree, view.accountAnchor, prLayoutStyleIntern(tree, &record));
        label(view.accountAnchor, current, textStyle(PrKitTextRole_Meta, kStatusTone));
        prKitIcon(kit, view.accountAnchor, {.icon = PrStudioIconKind_ChevronDown},
                  {.size = look.ui.meta_size * k() * look.ui.account_chevron_scale, .tone = kStatusTone, ._pad = {}});
        if (!asking && prKitActivated(kit, view.accountAnchor) && view.pickerCommand)
            view.pickerCommand(view.accountPicker ? "cancel" : "open");

        const bool open = !asking && view.accountPicker && view.accountPicker->tab == model.tab(model.active()).id;
        prKitSetOpen(kit, view.accountAnchor, open);
        const auto popover = prKitPopover(kit, view.accountAnchor, {}, {});
        if (!open || popover == kPrLayoutNodeNone) {
            view.lastHighlightedAccount.clear();
            if (open && view.pickerCommand) view.pickerCommand("cancel");
            return;
        }
        accountRows(popover);
    }

    void accountRows(PrLayoutNode parent) {
        // The fork handles arrow keys and Enter. Native focus follows that preview and remains available to mouse input.
        view.accountMenu = prKitMenu(kit, parent, {}, {.leavesFocus = true});
        captureShortcuts(view.accountMenu);
        if (!view.accountPicker) return;
        const auto& picker = *view.accountPicker;
        std::string chosen;
        for (std::size_t i = 0; i < picker.options.size(); ++i) {
            const auto& option = picker.options[i];
            const auto label = picker.rowLabel(option, view.windowApp.autoAccountLabel);
            const bool preview = i == picker.highlighted;
            const auto row = prKitMenuItem(kit, view.accountMenu,
                {.key = prHashString(sv(option.name), 0), .text = sv(label),
                 .icon = PrStudioIconKind(preview ? PrStudioIconKind_ChevronRight : PrStudioIconKind_None),
                 .checked = option.name == picker.current}, {});
            PrKitPlace rowSize{};
            rowSize.height = prKitPx(kit->theme.types[PrKitTextRole_Body].lineHeight + look.ui.account_row_extra_height * k());
            prKitPlace(kit, row, rowSize);
            view.accountRows.push_back(row);
            if (preview && view.lastHighlightedAccount != option.name) {
                if (view.dialogVisible && !view.lastHighlightedAccount.empty())
                    view.chirp(view.windowApp.surface.stepChirp);
                prUiSetFocus(ui, row);
                prUiReveal(ui, row, PrUiScrollBehavior_Instant);
                view.lastHighlightedAccount = option.name;
            }
            if (prKitActivated(kit, row)) chosen = option.name;
        }
        if (!chosen.empty() && view.chooseAccount) view.chooseAccount(chosen);
    }

    float tabAdvance(std::size_t index, const std::string& title) {
        auto& cached = view.tabWidths[index];
        if (cached.title != title) {
            if (!view.windowShaper && !fallbackTabShaper)
                fallbackTabShaper.reset(prTextShaperCreate(PrTextShaperBackend_Default));
            auto* shaper = view.windowShaper ? view.windowShaper : fallbackTabShaper.get();
            if (!tabLayout) tabLayout.reset(prTextLayoutCreate());
            cached = {title, 0};
            for (const auto role : {kTabRole, kSelectedTabRole}) {
                if (!shaper || !kit->fonts[role]) continue;
                const PrTextLayoutDesc desc{.text = sv(title), .font = kit->fonts[role], .shaper = shaper};
                prTextLayoutSet(tabLayout.get(), &desc);
                cached.advance = std::max(cached.advance, std::ceil(prTextLayoutExtent(tabLayout.get()).x));
            }
        }
        return cached.advance;
    }

    // A dialog that is typed into: at the window's top where the view asks for it (View::dialogsAtTop, iOS), where the
    // on-screen keyboard never covers it; centred otherwise. A modal is placed over the whole window, which knows
    // nothing of the keyboard's room.
    PrKitModalStyle modalStyle() const {
        PrKitModalStyle style{};
        style.inset = look.ui.dialog_inset * k();
        if (view.dialogsAtTop) style.placement = PrKitModalPlacement_Top;
        return style;
    }

    PrVec2 boardExtent() const {
        return {view.extent.x, std::max(0.0f, view.extent.y - view.headerHeight)};
    }

    // The selection shows on the click or the key, whatever the tab (Glenn, 2026-12-02: every visual change driven by
    // input happens on the input event; nothing blocks input). A dashboard tab is selected at once and its page
    // prepares its latest local frame behind it: until that is ready the pane shows the last frame the page recorded,
    // never a blank one (Board::show), and the preparation ends in build once the board has it.
    void select(std::size_t index) {
        if (index >= model.tab_count()) return;
        const auto& tab = model.tab(index);
        if (view.board && tab.kind == TabKind::Dashboard && model.active() != index) {
            if (view.pendingBoardId != tab.id) view.board->prepare(boardExtent());
            view.pendingBoardId = tab.id;
            if (!view.board->prepared()) prUiRequestFrame(ui);
        } else {
            if (view.pendingBoardId && view.board) view.board->cancelPreparation();
            view.pendingBoardId.reset();
            if (view.board && tab.kind == TabKind::Dashboard) view.board->home();
        }
        model.select_tab(index);
    }

    // A driver's error in plain words (sync::SessionEntry::detailStart): the sentence, and under it ui_text.show_details;
    // a click there shows the technical text after it (and hide_details hides it again). Only the sentence's own text
    // when the detail does not start between two characters.
    void detailNotice(PrLayoutNode bubble, const Tab& tab, std::size_t index, const Entry& e) {
        const std::size_t start = e.detailStart;
        if (start > e.text.size() || (start < e.text.size() && (static_cast<unsigned char>(e.text[start]) & 0xc0) == 0x80)) {
            message(bubble, e.text, EntryKind::Notice);
            return;
        }
        const std::pair<std::size_t, std::size_t> key{tab.id, index};
        const bool open = view.openDetails.contains(key);
        std::string_view plain = std::string_view(e.text).substr(0, start);
        while (!plain.empty() && (plain.back() == '\n' || plain.back() == ' ')) plain.remove_suffix(1);
        message(bubble, open ? std::string_view(e.text) : plain, EntryKind::Notice);
        const auto toggle = prKitButton(kit, bubble, {.key = prHashMixKeys(prHashString(sv("notice-detail"), tab.id), index),
            .text = sv(open ? look.words.hide_details : look.words.show_details)}, {});
        if (prKitActivated(kit, toggle)) {
            if (open) view.openDetails.erase(key);
            else view.openDetails.insert(key);
            prUiRequestFrame(ui);
        }
    }

    struct HeaderSpan {
        float left = 0;
        float right = 0;
        bool measured = true;
    };

    void strip(PrLayoutNode parent, PrKitTabs* tabs, std::size_t first, std::size_t end, const std::string& group,
            bool exchanges, bool fill, HeaderSpan& span) {
        syncTabs(tabs, first, end);
        PrLayoutNode row = prKitTabStrip(kit, parent, PrKitTabStrip{.key = prHashString(sv(group), 0), .tabs = tabs,
            .group = exchanges ? 0x4e78546162477270ull : 0, .reorderable = view.windowApp.surface.reorderTabs, .collapsesSingle = false, .disabled = false},
            PrKitChoiceStyle{.size = PrKitControlSize_Lg, .direction = PrKitDirection_Row});
        PrKitPlace rowPlace{};
        rowPlace.height = prKitPx(look.tabs.height * k() + look.ui.strip_border_height);
        rowPlace.flex = PrKitFlex_Fixed;
        prKitPlace(kit, row, rowPlace);
        if (fill) {
            // The empty tail is a drop target. Grow from the group's own width, never shrink it:
            // the lane scrolls when the groups do not fit. A trailing + stays beside the last tab.
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, row));
            auto flex = prLayoutFlexStyleRecord(tree, record.groups[PrLayoutGroup_Flex]);
            flex.grow = 1;
            record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(tree, &flex);
            prLayoutTreeFrameSetStyle(tree, row, prLayoutStyleIntern(tree, &record));
        }
        PrKitTabMove moved{};
        if (prKitTabMoved(kit, row, &moved) && moved.kind == PrKitTabMoveKind_Received && moved.id == view.draggingTab)
            drop = Drop{moved.id, group, moved.index};
        mirrorMove(tabs, first, end);
        const uint64_t selected = prKitTabsSelected(tabs);
        for (std::size_t i = first; i < end; ++i) {
            PrLayoutNode tab = prKitTab(kit, row, PrKitTab{.id = kitId(model.tab(i)), .disabled = false});
            const bool active = i == model.active();
            if (active || view.keyboardTabSelection) {
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, tab));
                auto& decorationGroup = record.groups[PrLayoutGroup_Decoration];
                auto decoration = prLayoutDecorationStyleRecord(tree, decorationGroup);
                if (active) {
                    if (view.energyTab != model.tab(i).id) {
                        view.tabEnergyTime = view.time;
                        view.energyTab = model.tab(i).id;
                        view.energyAccount.clear();
                    }
                    decoration.background = prColor16FromColor(highlight(look.tabs.selectedFill, look.tabs.selectedOpacity, view.tabEnergyTime));
                    radius(decoration, look.tabs.selectedRadius * k());
                } else {
                    decoration.background = {};
                }
                decoration.borderStyle[PrRectSide_Bottom] = PrDrawBorderStyle_None;
                decorationGroup = prLayoutDecorationStyleIntern(tree, &decoration);
                prLayoutTreeFrameSetStyle(tree, tab, prLayoutStyleIntern(tree, &record));
            }
            PrKitPlace tabPlace{};
            const bool currentAI = i == model.active() && model.tab(i).kind == TabKind::AI;
            const bool offersAccounts = std::find(view.windowApp.panels.begin(), view.windowApp.panels.end(),
                                                  Panel::Account) != view.windowApp.panels.end();
            const auto current = !view.windowApp.centeredAccounts && currentAI && offersAccounts && view.accountCaption ? view.accountCaption() : std::string();
            tabPlace.height = prKitPx((current.empty() ? std::min(look.tabs.tabHeight, look.tabs.height) : look.tabs.height) * k());
            tabPlace.align = PrKitAlign_Center;
            // A tablet's first tab starts on the content's edge (tabletEdge), as the transcript and the composer do.
            tabPlace.margin.left = i == 0 && tabletEdge(view) > 0 ? tabletEdge(view) :
                (i == 0 ? look.tabs.leading : look.tabs.gap) * k();
            // The tab's text is the AI's name alone (Glenn, 2026-12-04: "Always, only the AI name"), whatever its sessions.
            const auto titleText = i < view.windowApp.surface.tabTitles.size() ?
                view.windowApp.surface.tabTitles[i] : label(model.tab(i));
            const auto title = current.empty() ? tab :
                prKitBox(kit, tab, {}, {.direction = PrKitDirection_Column, .align = PrKitAlign_Start});
            const auto text = label(title, titleText, textStyle(static_cast<PrKitTextRole>(active ? kSelectedTabRole : kTabRole), PrKitTone_Primary));
            auto titleStyle = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, text));
            auto& colors = titleStyle.groups[PrLayoutGroup_Color];
            auto ink = prLayoutColorStyleRecord(tree, colors);
            ink.color = prColor16FromColor(rgb(active ? look.tabs.selectedInk : look.tabs.ink));
            colors = prLayoutColorStyleIntern(tree, &ink);
            prLayoutTreeFrameSetStyle(tree, text, prLayoutStyleIntern(tree, &titleStyle));
            if (!current.empty()) accountDropdown(title, current);
            if (look.tabs.reserveWidth) {
                const auto sides = [&](const PrLayoutStyle& record) {
                    const auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
                    const auto inset = [&](PrRectSide side) {
                        return prLayoutUnitToPx(prLayoutWordPxValue(box.padding[side].bits) + box.border[side]);
                    };
                    return inset(PrRectSide_Left) + inset(PrRectSide_Right);
                };
                float advance = tabAdvance(i, titleText);
                if (!current.empty()) {
                    // The wider of the title and its account button determines the selected tab's
                    // span. Read the actual button padding, border and gap from this round's kit.
                    const auto button = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, view.accountAnchor));
                    const auto flex = prLayoutFlexStyleRecord(tree, button.groups[PrLayoutGroup_Flex]);
                    auto& caption = view.accountMeasure;
                    if (caption.title != current) {
                        caption.title = current;
                        caption.advance = std::ceil(shapedAdvance(current, kit->fonts[PrKitTextRole_Meta]));
                    }
                    const float chevron = look.ui.meta_size * k() * look.ui.account_chevron_scale;
                    advance = std::max(advance, caption.advance + sides(button) + chevron +
                        prLayoutUnitToPx(prLayoutWordPxValue(flex.columnGap.bits)));
                }
                tabPlace.width = prKitPx(advance + sides(prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, tab))));
            }
            if (i <= model.active()) {
                span.measured = span.measured && tabPlace.width.kind == PrKitSizeKind_Px;
                span.left = span.right + tabPlace.margin.left;
                span.right = span.left + tabPlace.width.value;
            }
            prKitPlace(kit, tab, tabPlace);
            if (active && model.tab(i).kind == TabKind::AI) {
                view.menuAnchor = tab;          // the session menu (routeSessionMenu), or on a touch screen the account menu
                view.menuAnchorText = text;
            }
            view.tabNodes[i] = tab;
        }
        // A click on a tab, or Left or Right on a focused one, selects in the kit: made through the model's select_tab.
        // Right on the last tab selects kNoTab, which selects nothing: the next round puts the selection back.
        const uint64_t now = prKitTabsSelected(tabs);
        if (now != selected && now != kNoTab) {
            select(first + prKitTabsIndex(tabs, now));
            return;
        }
        // Left on the focused tab first in its strip, or Right on the last, where the kit stops: the key steps as its
        // Command chord does, the window's select_tab binding on that arrow (window.star tab_navigation, round the
        // row's ends with tab_navigation_wrap), across strips, with that binding's cue and repeat (Glenn, 2026-12-09:
        // "can you please make it so that the tab menu left/right wraps around selection", "in all cases").
        const std::size_t active = model.active();
        if (active < first || active >= end || active >= view.tabNodes.size() ||
                view.tabNodes[active] == kPrLayoutNodeNone || prUiFocus(ui) != view.tabNodes[active])
            return;
        for (const auto& [arrow, edge] : {std::pair{PrAppKey_Left, first}, std::pair{PrAppKey_Right, end - 1}}) {
            if (active != edge || !prUiKeyPressed(ui, view.tabNodes[active], arrow, 0)) continue;
            const auto& bindings = view.windowApp.shortcuts;
            const auto step = std::find_if(bindings.begin(), bindings.end(), [&](const Shortcut& s) {
                return s.command == WindowCommand::SelectTab && s.key == arrow;
            });
            if (step != bindings.end() && (step->repeats || !prUiKeyRepeated(ui))) shortcut(*step);
            return;
        }
    }

    // Prax keeps click selection independent of drag admission. Every contiguous group has its own strip. A fork
    // that permits transfers uses the kit's cross-strip drop event, naming the source instance and destination slot.
    void strips(PrLayoutNode window) {
        view.tabWidths.resize(model.tab_count());
        view.tabNodes.assign(model.tab_count(), kPrLayoutNodeNone);
        view.accountAnchor = kPrLayoutNodeNone;
        view.accountMenu = kPrLayoutNodeNone;
        view.accountRows.clear();
        view.menuAnchor = view.menuAnchorText = kPrLayoutNodeNone;
        view.headerTabs = kPrLayoutNodeNone;
        view.headerHeight = 0;
        if (!view.windowApp.surface.showTabs) return;
        const bool exchanges = std::any_of(view.windowApp.groups.begin(), view.windowApp.groups.end(),
            [](const TabGroup& group) { return !group.acceptsFrom.empty(); });
        if (const PrUiPayload* dragging = prUiDragging(ui)) view.draggingTab = dragging->value;
        const bool many = model.tab_count() && model.tab(0).group != model.tab(model.tab_count() - 1).group;
        const bool clock = !view.windowApp.surface.clockText.empty();
        const float height = look.tabs.height * k() + look.ui.strip_border_height;
        const auto notch = view.headerNotch;
        const bool obstructed = view.windowApp.surface.flags.notch_aware && notch.right > notch.left &&
            notch.bottom > 0 && notch.top < height && notch.left < view.extent.x && notch.right > 0;
        const float leftWidth = std::clamp(notch.left - look.ui.notch_margin * k(), 0.f, view.extent.x);
        const float rightStart = std::clamp(notch.right + look.ui.notch_margin * k(), 0.f, view.extent.x);
        const bool lanes = obstructed && leftWidth >= look.ui.notch_min_lane_width * k() &&
            view.extent.x - rightStart >= look.ui.notch_min_lane_width * k();
        if (model.tab_count() || clock || obstructed)
            view.headerHeight = (lanes ? std::max(height, notch.bottom) : height + (obstructed ? notch.bottom : 0)) +
                look.ui.tab_divider_height;
        // When a narrow view or large text leaves too little room beside the notch, the header moves below it.
        if (obstructed && !lanes) {
            const auto band = element(window, Part::StripRow);
            prKitPlace(kit, band, {.height = prKitPx(notch.bottom), .flex = PrKitFlex_Fixed});
        }
        // The + after the last tab, where a window has no Command-T to hand (the iPad's, newTerminalButton): a new
        // terminal, while one can be opened. It shares a row with the strips.
        const bool plus = view.newTerminalButton && view.terminals != nullptr && view.terminals->available();
        // The tabs share one horizontal scrollport, even without a notch. A fixed first group or the
        // terminal button must never push another group past the clock or widen the window.
        const bool hasStrip = model.tab_count() || plus;
        const PrLayoutNode row = hasStrip || clock || obstructed ? element(window, Part::StripRow) : window;
        if (lanes)
            prKitPlace(kit, row, {.height = prKitPx(std::max(height, notch.bottom)), .flex = PrKitFlex_Fixed});
        PrLayoutNode tabsParent = row;
        if (hasStrip || obstructed) {
            PrKitBoxStyle lane{};
            lane.direction = PrKitDirection_Row;
            lane.overflow = PrKitOverflow_Scroll;
            lane.place.minWidth = prKitPx(0);
            lane.place.flex = static_cast<PrKitFlex>(lanes ? PrKitFlex_Fixed : PrKitFlex_Fill);
            if (lanes) lane.place.width = prKitPx(leftWidth);
            tabsParent = prKitBox(kit, row, {.key = prHashString(sv("header-tabs"), 0)}, lane);
            view.headerTabs = tabsParent;
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, tabsParent));
            auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            box.overflowY = PrLayoutOverflow_Hidden;
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            prLayoutTreeFrameSetStyle(tree, tabsParent, prLayoutStyleIntern(tree, &record));
        }
        HeaderSpan span;
        for (std::size_t first = 0; first < model.tab_count();) {
            const auto& group = model.tab(first).group;
            auto end = first + 1;
            bool extensions = model.tab(first).kind == TabKind::Extension;
            while (end < model.tab_count() && model.tab(end).group == group) {
                extensions = extensions && model.tab(end).kind == TabKind::Extension;
                ++end;
            }
            auto& tabs = view.groupStrips[group];
            if (!tabs) tabs.reset(prKitTabsCreate());
            if (many && extensions) {
                caption(tabsParent, group, textStyle(PrKitTextRole_BodySmall, kStatusTone));
                if (first <= model.active()) span.measured = false;
            }
            strip(tabsParent, tabs.get(), first, end, group, exchanges, !plus && end == model.tab_count(), span);
            first = end;
        }
        if (plus) {
            const PrLayoutNode button = prKitButton(kit, tabsParent, {.key = prHashString(sv("new-terminal"), 0),
                .text = sv("+")}, {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Lg});
            prKitPlace(kit, button, {.flex = PrKitFlex_Fixed, .align = PrKitAlign_Center});
            if (prKitActivated(kit, button)) openTerminal();
        }
        if (drop.id) {
            for (std::size_t i = 0; i < model.tab_count(); ++i) {
                if (kitId(model.tab(i)) == drop.id && model.move_to_group(i, drop.group, drop.slot)) {
                    if (view.moved) view.moved();
                    break;
                }
            }
        }
        float laneWidth = lanes ? leftWidth : view.extent.x;
        PrLayoutNode clockParent = row;
        if (lanes) {
            prKitBox(kit, row, {}, {.place = {.width = prKitPx(rightStart - leftWidth), .flex = PrKitFlex_Fixed}});
            clockParent = prKitBox(kit, row, {}, {.direction = PrKitDirection_Row, .justify = PrKitJustify_End,
                .overflow = PrKitOverflow_Clip, .place = {.minWidth = prKitPx(0), .flex = PrKitFlex_Fill}});
        }
        if (clock) {
            if (!obstructed && !hasStrip)
                prKitPlace(kit, prKitBox(kit, row, {}, {}), {.flex = PrKitFlex_Fill});
            auto clockStyle = textStyle(PrKitTextRole_Meta, kStatusTone, PrKitTextAlign_End);
            clockStyle.wrap = PrKitWrap_Clip;
            const auto node = label(clockParent, view.windowApp.surface.clockText, clockStyle);
            ink(node, look.colors.clock_ink);
            PrKitPlace place{};
            place.flex = PrKitFlex_Fixed;
            place.align = PrKitAlign_Center;
            place.margin.left = look.ui.clock_margin_left * k();
            place.margin.right = look.ui.clock_margin_right * k();
            place.margin.top = look.ui.clock_offset_y * k();
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
            auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
            auto face = prTextFontStyle(font.font);
            face.size = look.ui.clock_size * k();
            if (!view.clockFont || prTextFontStyle(view.clockFont.get()).size != face.size) {
                const PrTextFontDesc desc{.set = kit->theme.fonts, .families = &kit->theme.ui,
                    .familyCount = 1, .style = face, .locale = prTextFontLocale(font.font)};
                view.clockFont.reset(prTextFontCreate(&desc));
                view.clockMeasure.title.clear();
            }
            font.font = view.clockFont.get();
            record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &font);
            prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
            if (!lanes && hasStrip) {
                // The clock and selection may change in the same frame as a resize. Use this frame's
                // text and extent. Give a wide selected pill priority over the date on a narrow window.
                auto& cached = view.clockMeasure;
                if (cached.title != view.windowApp.surface.clockText) {
                    cached.title = view.windowApp.surface.clockText;
                    cached.advance = std::ceil(shapedAdvance(cached.title, font.font));
                }
                const float reserve = span.measured ? span.right - span.left : 0;
                const float room = std::max(0.f, laneWidth - reserve);
                place.margin.right = std::min(place.margin.right, room);
                place.margin.left = std::min(place.margin.left, room - place.margin.right);
                const float margins = place.margin.left + place.margin.right;
                const float width = std::min(cached.advance, std::max(0.f, room - margins));
                place.width = prKitPx(width);
                laneWidth -= margins + width;
            }
            prKitPlace(kit, node, place);
        }
        if (model.tab_count()) {
            const auto selected = kitId(model.tab(model.active()));
            const float width = laneWidth / k();
            const bool changed = selected != view.revealedHeaderTab || width != view.revealedHeaderWidth ||
                (span.measured && span.right != view.revealedHeaderEnd);
            if (changed || (view.headerRevealAfter && view.frameSerial > view.headerRevealAfter)) {
                // Prax reveal uses the preceding layout. For reserved tab widths we already know the
                // selected interval and the current port, even before the very first layout.
                if (span.measured) {
                    const float previous = prLayoutUnitToPx(prLayoutNodeScroll(tree, tabsParent).x);
                    const float offset = std::min(span.left, std::max(previous, span.right - laneWidth));
                    prLayoutNodeSetScroll(tree, tabsParent, {prLayoutUnitFromPx(offset), {}});
                    view.headerRevealAfter = 0;
                } else {
                    // With automatic widths or extension captions, reveal once more after the new
                    // layout. Do not pin the strip on every frame and fight the person's scrolling.
                    prUiReveal(ui, view.tabNodes[model.active()], PrUiScrollBehavior_Instant);
                    view.headerRevealAfter = changed ? view.frameSerial : 0;
                    if (changed) prUiRequestFrame(ui);
                }
            }
            view.revealedHeaderTab = selected;
            view.revealedHeaderEnd = span.measured ? span.right : 0;
            view.revealedHeaderWidth = width;
        } else {
            view.revealedHeaderTab = 0;
            view.revealedHeaderWidth = 0;
            view.headerRevealAfter = 0;
        }
        if (model.tab_count() > 0 || clock || obstructed) {
            const auto divider = element(window, Part::TabDivider);
            // In the header's row the tab strip (Prax's kit) is a px taller than the row, so its rule lies over the
            // divider's top, but only as far as the tabs reach: the divider draws that rule as its own top, so the line
            // is one line across the width, under the tabs and the clock alike.
            if (row != window) {
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, divider));
                auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
                box.border[PrRectSide_Top] = prLayoutUnitFromPx(look.ui.strip_border_height);
                record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
                auto decoration = prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
                decoration.borderStyle[PrRectSide_Top] = PrDrawBorderStyle_Solid;
                decoration.borderColor[PrRectSide_Top] = prColor16FromColor(rgb(look.colors.control_divider));
                record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
                prLayoutTreeFrameSetStyle(tree, divider, prLayoutStyleIntern(tree, &record));
            }
        }
        if (!prUiDragging(ui)) view.draggingTab = 0;
        keepFocusOnTheActiveTab();
    }

    // A press focuses the tab it lands on (ui.cpp PointerDown), a drag included, and the sprint tab has no prompt to
    // take the focus back: left there, the focus ring stood on the dragged tab once a key made the focus visible (an
    // Escape that hid the overlay), and Enter or Space reaching the tree selected it. So the keyboard focus never rests
    // on a tab other than the active one: it goes to the active tab, and the prompt or a terminal takes it from there
    // later in the round, as each does every round.
    void keepFocusOnTheActiveTab() {
        const std::size_t active = model.active();
        for (std::size_t i = 0; i < view.tabNodes.size(); ++i) {
            if (i != active && view.tabNodes[i] != kPrLayoutNodeNone && prUiFocus(ui) == view.tabNodes[i] &&
                    active < view.tabNodes.size() && view.tabNodes[active] != kPrLayoutNodeNone)
                prUiSetFocus(ui, view.tabNodes[active]);
        }
    }

    // An AI's tab shows the AI's name; a dashboard's its name (the server's, sync/dashboards.h); a terminal's its label
    // (Terminals::title: the machine its ssh reaches, or the title its shell set). An untitled terminal starts blank.
    std::string label(const Tab& tab) {
        if (tab.kind == TabKind::AI || tab.kind == TabKind::Extension || tab.kind == TabKind::Dashboard)
            return std::string(tab.displayName());
        return view.terminals != nullptr ? view.terminals->title(tab.id) : std::string();
    }

    // Each AI keeps its scroll while another shows, wherever its tab stands: an AI that showed its newest entry
    // (and one never shown) comes back at its newest entry, and one scrolled up comes back at the same offset from the
    // top, where the same entries show, since entries only arrive at the end. Returns false if the transcript should not
    // follow its end this round: it put back a view scrolled up, and the last layout was another AI's.
    bool keepScroll(PrLayoutNode scroller, std::size_t id) {
        if (view.shown == id)
            return true;
        leaveTranscript();
        view.shown = id;
        if (view.scrolls[id] == View::kAtEnd) {
            // An offset past the end, which layout clamps to the end of the content this round makes, as prUiFollowEnd
            // sets it (ui.cpp 2488-2493): prUiFollowEnd itself reads the last layout, which was another AI's.
            prLayoutNodeSetScroll(tree, scroller, PrLayoutVec{prLayoutUnitFromPx(0), PrLayoutUnit{INT32_MAX}});
            return true;
        }
        prLayoutNodeSetScroll(tree, scroller, PrLayoutVec{prLayoutUnitFromPx(0), prLayoutUnitFromPx(view.scrolls[id])});
        return false;
    }

    // The tab's output state goes with the session it shows (View::sessionOutputs; Glenn, 2026-12-05: "Everything inside
    // the output window of a session, belongs to that session."): when the tab now shows another session than the one
    // whose state it holds, the leaving session keeps its scroll, hide-mode anchor, open details and find bar, and the
    // coming one's come back (a session never shown here: at its newest entry, nothing open, no find bar). The prompt
    // and its draft are not part of it.
    void followSession(const Tab& tab) {
        if (tab.kind != TabKind::AI || !view.tabSession) return;
        const std::uint64_t now = view.tabSession(tab.id);
        auto [at, fresh] = view.outputSession.try_emplace(tab.id, now);
        if (fresh || at->second == now) return;
        const std::uint64_t was = at->second;
        at->second = now;
        if (view.shown == tab.id) leaveTranscript();     // the scroller's offset is `was`'s
        const std::size_t size = std::max(model.tab_count(), tab.id + 1);
        if (view.scrolls.size() < size) view.scrolls.resize(size, View::kAtEnd);
        if (view.hideAnchors.size() < size) view.hideAnchors.resize(size);
        View::SessionOutput leaving;
        leaving.scroll = view.scrolls[tab.id];
        leaving.anchor = view.hideAnchors[tab.id];
        for (auto it = view.openDetails.begin(); it != view.openDetails.end();) {
            if (it->first != tab.id) {
                ++it;
                continue;
            }
            leaving.details.insert(it->second);
            it = view.openDetails.erase(it);
        }
        if (view.find.open && view.find.tab == tab.id) leaving.find = view.find.matches.query();
        if (was != 0) view.sessionOutputs[was] = std::move(leaving);
        View::SessionOutput coming;
        if (const auto kept = view.sessionOutputs.find(now); now != 0 && kept != view.sessionOutputs.end()) {
            coming = std::move(kept->second);
            view.sessionOutputs.erase(kept);
        }
        view.scrolls[tab.id] = coming.scroll;
        view.hideAnchors[tab.id] = coming.anchor;
        for (const std::size_t index : coming.details) view.openDetails.insert({tab.id, index});
        if (coming.find) {
            view.find.open = true;
            view.find.tab = tab.id;
            view.find.matches.setQuery(*coming.find);
            view.find.matches.forget();     // the entries it searches are the coming session's
            view.findStale = true;
        } else if (view.find.tab == tab.id && view.find.open) {
            view.find.open = false;
            view.find.field = kPrLayoutNodeNone;
        }
        // The layout puts the coming session's scroll back as a switch of tab does (keepScroll).
        if (view.shown == tab.id) view.shown = ~std::size_t(0);
    }

    // Keeps the scroll of the AI the transcript showed last round (by Tab::id; the AIs' ids are 0 to the number
    // of AIs less one, below tab_count()).
    void leaveTranscript() {
        view.scrolls.resize(model.tab_count(), View::kAtEnd);
        PrLayoutScrollInfo info{};
        if (view.shown < view.scrolls.size() && view.transcript != kPrLayoutNodeNone &&
                prLayoutNodeScrollInfo(tree, view.transcript, &info) && info.scrollContainer)
            view.scrolls[view.shown] =
                info.offset.y.raw < info.range.bottom.raw ? prLayoutUnitToPx(info.offset.y) : View::kAtEnd;
    }

    // Hide mode's key (docs/policy.md, "Hide mode"): every AI's transcript changes mode at once. Each that is scrolled
    // up keeps the entry at the top of its view there (View::hideAnchors, taken up by transcript()); one at its end
    // stays at its end, following what arrives. Nothing else moves: the prompt, its draft and the selection of tabs.
    void toggleHideMode() {
        leaveTranscript();
        view.hideAnchors.assign(view.scrolls.size(), std::nullopt);
        for (std::size_t t = 0; t < model.tab_count(); ++t) {
            const Tab& tab = model.tab(t);
            if (tab.kind != TabKind::AI || tab.id >= view.scrolls.size() || view.scrolls[tab.id] == View::kAtEnd)
                continue;
            TranscriptItems& items = itemsOf(tab);
            const float offset = view.scrolls[tab.id];
            float y = items.inset;
            float entryTop = y;     // the top of the entry's first item (a long entry has an item a piece)
            for (std::size_t i = 0; i < items.first.size(); ++i) {
                const float h = heightOf(items, i, tab);
                if (items.pieces[i].index == 0) entryTop = y;
                if (y + h > offset) {
                    view.hideAnchors[tab.id] = HideAnchor{items.first[i], offset - entryTop};
                    break;
                }
                y += h;
            }
        }
        // What the last round declared belongs to the mode it showed: neither mode measures it again.
        for (auto* all : {&view.items, &view.hiddenItems}) {
            for (auto& items : *all) {
                items.declared.clear();
                items.column = kPrLayoutNodeNone;
            }
        }
        view.hideMode = !view.hideMode;
        view.findStale = true;
        if (view.hideModeChanged) view.hideModeChanged();
    }

    // The prompt is not declared this round. A focus left on it goes with it: what shows in its place may reuse its
    // parent's node (a terminal tab's view is the first element under `window`, as an AI's panels, which hold the
    // prompt, were), so a focus kept on the gone prompt reads as within the new view (prUiIsFocusWithin), the terminal
    // asks for none, and what is typed next goes nowhere.
    void promptGone() {
        if (view.prompt != kPrLayoutNodeNone && prUiFocus(ui) == view.prompt)
            prUiSetFocus(ui, kPrLayoutNodeNone);
        view.prompted = ~std::size_t(0);
        view.prompt = kPrLayoutNodeNone;
        view.promptQuoteBars.clear();
        view.promptBox = kPrLayoutNodeNone;
    }

    // A terminal tab: its terminal fills the window's width and the height below the strip, with no prompt. The
    // transcript and the prompt are not declared, so the AI shown before keeps its scroll, and its draft comes back
    // with the caret at its end.
    void terminal(PrLayoutNode window, const Tab& tab) {
        if (view.shown != ~std::size_t(0))
            leaveTranscript();
        view.shown = ~std::size_t(0);
        view.transcript = kPrLayoutNodeNone;
        promptGone();
        HitchScope scope(view.hitch, Phase::TerminalTab, std::uint32_t(tab.id));
        // A terminal that comes to show drops the focus the tab before it left. The terminal's view is the first element
        // under `window`, as is what the tab before declared there (with the centred account menu, an AI's panels,
        // which hold the prompt), so it is the same node: while the focus stood on the gone prompt, the terminal found
        // the focus within its view (prUiIsFocusWithin) and asked for none, the round ended with no focus, and what was
        // typed went nowhere.
        if (view.terminalShown != tab.id) {
            view.terminalShown = tab.id;
            prUiSetFocus(ui, kPrLayoutNodeNone);
        }
        // A shell that cannot run here at all (on Windows, no WSL2): the line that says what is missing, centred as the
        // sprint tab's is.
        const std::string problem = view.terminals->problem(tab.id);
        if (!problem.empty()) {
            element(window, Part::BoardBox);
            caption(wholeWindowLine("terminal_problem"), problem,
                textStyle(PrKitTextRole_Body, kNoticeTone, PrKitTextAlign_Center));
            return;
        }
        view.terminals->show(tab.id, window);
        if (view.terminals->takeCloseAsked(tab.id))
            shortcut(Shortcut{.key = PrAppKey(0), .modifiers = 0, .command = WindowCommand::CloseTerminal,
                              .argument = 0});
    }

    // The sprint tab: its page fills the window's width and the height below the strip, with no prompt; or, while there
    // is no page to show, the line that says why. With no AIs, a caption beneath the board gives the reason.
    // Like a terminal tab, it leaves the AI shown before with its scroll and its draft.
    void sprint(PrLayoutNode window) {
        if (view.shown != ~std::size_t(0))
            leaveTranscript();
        view.shown = ~std::size_t(0);
        view.transcript = kPrLayoutNodeNone;
        promptGone();
        // The box takes the room the strip leaves; the page is laid out at the box's extent from the last
        // layout (the strip's height beneath the window's in the first).
        PrLayoutNode box = element(window, Part::BoardBox);
        PrVec2 extent = boardExtent();
        if (view.boardBox != kPrLayoutNodeNone) {
            PrRect last = prLayoutRectToPx(prLayoutNodeBounds(tree, view.boardBox, PrLayoutCoordinates_Layout));
            if (last.right - last.left >= 1 && last.bottom - last.top >= 1)
                extent = PrVec2{last.right - last.left, last.bottom - last.top};
        }
        view.boardBox = box;
        std::string problem = look.words.dashboard_unavailable;
        if (view.board == nullptr || !view.board->show(box, extent, &problem)) {
            if (view.board != nullptr && view.board->loadFailed()) problem = look.words.dashboard_failed;
            if (view.connecting) {
                connectingMessage(wholeWindowLine("connecting"));
                return;
            }
            caption(wholeWindowLine("dashboard_failed"), problem,
                textStyle(PrKitTextRole_Body, kNoticeTone, PrKitTextAlign_Center));
            // A dashboard waits on the server, so the link's own line shows under it while there is one: connecting,
            // lost, or why it failed (a host key that changed, a key the server did not take), never hidden behind
            // the wait.
            if (!view.status.empty())
                caption(wholeWindowLine("dashboard_status", true), view.status, textStyle(PrKitTextRole_BodySmall, kStatusTone, PrKitTextAlign_Center));
        }
    }

    // Each round: a terminal whose shell ended closes; every other terminal that does not show is serviced, so that
    // its title, alerts and exit stay current.
    void serviceTerminals() {
        if (view.terminals == nullptr)
            return;
        for (std::size_t i = model.tab_count(); i-- > 0;) {
            const Tab& tab = model.tab(i);
            if (tab.kind != TabKind::Terminal)
                continue;
            const std::size_t id = tab.id;
            HitchScope scope(view.hitch, Phase::TerminalTab, std::uint32_t(id));
            if (view.terminals->ended(id)) {
                model.close_tab(i);
                view.terminals->close(id);
            } else if (i != model.active()) {
                view.terminals->update(id);
            }
        }
        serviceClosedTerminals();
    }

    // Each round: the terminals Command-W closed and whose shells are kept (terminal_undo.h) run on unseen, serviced as
    // a hidden tab is; one whose shell ended, or whose terminal_undo_close_seconds are past, ends as a close ended it
    // before. Time is the frame's (View::time).
    void serviceClosedTerminals() {
        if (view.terminals == nullptr || view.closedTerminals.empty())
            return;
        for (const std::size_t id : view.closedTerminals.ids()) {
            if (view.terminals->ended(id)) {
                view.closedTerminals.remove(id);
                view.terminals->close(id);
            }
        }
        for (const std::size_t id : view.closedTerminals.expire(view.time, view.windowApp.surface.terminalUndoCloseSeconds))
            view.terminals->close(id);
        for (const std::size_t id : view.closedTerminals.ids()) {
            HitchScope scope(view.hitch, Phase::TerminalTab, std::uint32_t(id));
            view.terminals->update(id);
        }
    }

    // The AI's transcript as laid out (TranscriptItems), with the entries that arrived since grouped into items:
    // an entry each, and a run of tool lines one item. Each mode of hide mode keeps its own (View::hiddenItems), so
    // that a change of mode finds the heights it laid out before; an item of one entry the other mode has laid out
    // starts with its height from there.
    TranscriptItems& itemsOf(const Tab& tab) { return itemsOf(tab, view.hideMode); }
    TranscriptItems& itemsOf(const Tab& tab, bool hide) {
        auto& all = hide ? view.hiddenItems : view.items;
        auto& other = hide ? view.items : view.hiddenItems;
        if (all.size() <= tab.id)
            all.resize(tab.id + 1);
        TranscriptItems& items = all[tab.id];
        if (items.generation != tab.transcriptGeneration) {
            items = {};
            items.generation = tab.transcriptGeneration;
            items.steps = look.textSteps;
        }
        // The other mode's items, where their heights hold at this text scale: an item of one entry stands the same in
        // both modes but for the gap after it.
        const TranscriptItems* known = other.size() > tab.id && other[tab.id].generation == tab.transcriptGeneration &&
            other[tab.id].steps == look.textSteps && items.steps == look.textSteps ? &other[tab.id] : nullptr;
        const float shorter = (look.ui.entry_gap - look.ui.line_pitch) * k();   // a paragraph's gap, not an entry's
        const std::vector<Entry>& entries = tab.transcript;
        const bool folds = hide && look.transcriptStyle.hideModeFoldsPeerTalk;
        std::size_t laidOut = entries.size();
        for (std::size_t i = items.entries; i < entries.size(); ++i) {
            const Entry& e = entries[i];
            // Peer talk, in hide mode, shows nothing: no line, no count, no space (docs/peer-talk.md; Glenn,
            // 2026-12-02: "i don't need or want to see 3 messages with stella"). The one exception is the AI's text
            // that ends a peer turn with a question, which the person is the one to answer: it stands as the AI's
            // text does, once its turn is known to be over (until then nothing after it is laid out).
            if (folds && e.peer) {
                const CursorState cursor = view.cursor ? view.cursor(tab.id) : CursorState::None;
                const bool busy = cursor == CursorState::Busy || cursor == CursorState::Working;
                const bool growingPeer = view.growingPeer && view.growingPeer(tab.id);
                const PeerShown shown = peerShown(entries, i, busy, growingPeer);
                if (shown == PeerShown::Undecided) {
                    laidOut = i;
                    break;
                }
                if (shown == PeerShown::Hidden)
                    continue;
            } else if (hiddenEntry(e, hide)) {
                continue;
            }
            // An AI text that goes on the AI's block before it (Entry::continues), with nothing shown between, is that
            // item's: the two draw as one text (joinedReply), wherever the server cut the block (2026-11-30: a reply's
            // link drew as `[name` and `](file:///...)` two paragraphs apart, a message from another AI hidden between).
            if (e.kind == EntryKind::AI && e.continues && !items.first.empty() &&
                    entries[items.first.back()].kind == EntryKind::AI) {
                uncutItem(items);    // a joined text draws whole: its pieces were cut from its first entry's alone
                items.lines.back() += uint32_t(std::count(e.text.begin(), e.text.end(), '\n'));
                items.chars.back() += uint32_t(e.text.size());
                items.count.back() = uint32_t(i + 1 - items.first.back());
                items.height.back() = 0;    // it grew: laid out again before its height is known
                continue;
            }
            // AI text after AI text with nothing shown between reads as one reply in both modes, so toggling hide mode
            // never shuffles adjacent AI blocks when nothing visible stands between them.
            const bool continues = e.kind == EntryKind::AI && !items.first.empty() &&
                entries[items.first.back()].kind == EntryKind::AI;
            if (continues && items.height.back() > 0)
                items.height.back() = std::max(items.height.back() - shorter, 0.0f);
            uint32_t lines = 1;
            for (char c : e.text)
                lines += c == '\n' ? 1 : 0;
            const bool joins = e.kind == EntryKind::Tool && i != 0 && entries[i - 1].kind == EntryKind::Tool &&
                !items.first.empty() && items.first.back() + items.count.back() == i;
            if (joins) {
                items.lines.back() += 1;
                items.chars.back() += uint32_t(e.text.size());
                items.count.back() += 1;
                items.height.back() = 0;    // it grew: laid out again before its height is known
                continue;
            }
            // A long entry stands as one item until it comes into sight, then is cut into its pieces (declareItems,
            // cutItem), so that a long reply arriving parses nothing on the frame it arrives.
            const bool longEntry = !view.wholeEntries && e.kind == EntryKind::AI && e.text.size() > kPieceEntryBytes;
            float height = 0;
            if (known != nullptr && e.kind != EntryKind::Tool && !longEntry) {
                const auto at = std::lower_bound(known->first.begin(), known->first.end(), uint32_t(i));
                const auto j = std::size_t(at - known->first.begin());
                if (at != known->first.end() && *at == i && known->count[j] == 1 && known->height[j] > 0) {
                    // Its height there with an entry's gap after it, however the other mode spaced what follows.
                    const bool shortened = j + 1 < known->continues.size() && known->continues[j + 1] == kItemContinuesReply;
                    height = known->height[j] + (shortened ? shorter : 0);
                }
            }
            // An account switch replaces the switch shown just above it: a run of switches with nothing shown between
            // them is one bubble, the latest (Glenn, 2026-12-01: "can you make them just a status notification that
            // replaces the previous one, not stacking like this?"). A switch with something after it (a prompt, the
            // AI's work) stays where it happened: "if I actually type some stuff and engage with the AI and the AI
            // works then yes, sure stick it in the history."
            // So does a compaction after the compaction shown just above it: two in a row are one bubble, never stacked (Glenn,
            // 2026-12-01, of compacting: "Can we have compacting as a green bubble?"; docs/compaction.md).
            const bool switchRun = !switchLine(e).empty() && !items.first.empty() && items.count.back() == 1 &&
                !switchLine(entries[items.first.back()]).empty();
            const bool compactionRun = e.compaction && !items.first.empty() && items.count.back() == 1 &&
                entries[items.first.back()].compaction;
            if (switchRun || compactionRun) {
                items.first.pop_back();
                items.lines.pop_back();
                items.chars.pop_back();
                items.count.pop_back();
                items.height.pop_back();
                items.continues.pop_back();
                items.pieces.pop_back();
                std::erase_if(items.declared, [&](const auto& d) { return d.first >= items.first.size(); });
            }
            items.first.push_back(uint32_t(i));
            items.lines.push_back(lines);
            items.chars.push_back(uint32_t(e.text.size()));
            items.count.push_back(1);
            items.height.push_back(height);
            items.continues.push_back(continues ? kItemContinuesReply : kItemAfterEntry);
            EntryPiece piece;
            if (longEntry) piece.count = 0;     // not cut yet
            items.pieces.push_back(piece);
        }
        items.entries = laidOut;
        // Backfill heights measured in the other mode since these items were grouped (for example, after toggling hide
        // mode at the foot, scrolling up in one mode, and toggling again).
        if (known != nullptr && (items.width < 1 || known->width < 1 || std::abs(items.width - known->width) < 1)) {
            for (std::size_t m = 0; m < items.first.size(); ++m) {
                if (items.height[m] > 0 || items.count[m] != 1 || items.pieces[m].count != 1) continue;
                const std::uint32_t entry = items.first[m];
                if (entries[entry].kind == EntryKind::Tool) continue;
                const auto at = std::lower_bound(known->first.begin(), known->first.end(), entry);
                const auto j = std::size_t(at - known->first.begin());
                if (at != known->first.end() && *at == entry && known->count[j] == 1 &&
                        known->pieces[j].count == 1 && known->height[j] > 0) {
                    const bool knownShort = j + 1 < known->continues.size() && known->continues[j + 1] == kItemContinuesReply;
                    const bool itemShort = m + 1 < items.continues.size() && items.continues[m + 1] == kItemContinuesReply;
                    items.height[m] = std::max(known->height[j] + (knownShort ? shorter : 0) - (itemShort ? shorter : 0), 0.0f);
                }
            }
        }
        return items;
    }

    // A piece of a long entry as itemsOf makes it an item: the piece, its lines and bytes for its estimated height
    // (heightOf), and how it stands below the piece above it.
    struct PieceSpan {
        EntryPiece piece;
        std::uint32_t lines = 1;
        std::uint32_t chars = 0;
        std::uint8_t after = kItemAfterEntry;
    };

    static bool quotedParagraph(const ChatParagraph& p) {
        return !p.runs.empty() && p.runs.front().role == PrKitTextRole_Body && p.runs.front().text.starts_with("│ ");
    }
    // A paragraph's bytes as it is drawn: its runs, a table's cells.
    static std::uint32_t paragraphBytes(const ChatParagraph& p) {
        std::size_t n = p.marker.size();
        for (const auto& run : p.runs) n += run.text.size();
        for (const auto& row : p.tableRows)
            for (const auto& cell : row)
                for (const auto& run : cell.runs) n += run.text.size();
        return std::uint32_t(n);
    }
    // Whether an entry is laid out by its pieces: an AI's reply past kPieceEntryBytes, in Markdown, that is not a usage
    // report (those keep their own layout) nor one label of plain text.
    const ChatMarkdown* piecedMarkdown(const Tab& tab, std::size_t i) {
        if (i >= tab.transcript.size()) return nullptr;
        const Entry& e = tab.transcript[i];
        if (view.wholeEntries || e.kind != EntryKind::AI || e.text.size() <= kPieceEntryBytes || !look.transcriptStyle.markdown ||
                isCostReport(e.text) || answersUsage(tab, i))
            return nullptr;
        const auto& paragraphs = view.markdown.get(e.text, false);
        if (paragraphs.size() == 1 && paragraphs.front().runs.size() == 1 && paragraphs.front().tableRows.empty() &&
                paragraphs.front().runs.front().text == e.text)
            return nullptr;
        return &paragraphs;
    }

    // The pieces of the entry at `i` (EntryPiece): one, the whole entry, unless it is long (piecedMarkdown). A long
    // entry is cut between paragraphs where neither is a quote or an image and the gap is a paragraph's, and a paragraph longer than a piece inside
    // itself: a code block at a line feed, a table between rows, prose (not a list item or a quote) after a space. Each
    // piece holds about kPieceBytes of drawn text. Depends only on the entry's text, so both modes of hide mode, every
    // width and every text scale cut it the same.
    std::vector<PieceSpan> piecesOf(const Tab& tab, std::size_t i) {
        const ChatMarkdown* parsed = piecedMarkdown(tab, i);
        if (!parsed) return {PieceSpan{}};
        const ChatMarkdown& paragraphs = *parsed;
        std::vector<PieceSpan> spans(1);
        std::uint32_t bytes = 0;    // in the piece being made
        const auto cut = [&](EntryCut at, std::uint8_t after) {
            spans.back().piece.to = at;
            spans.back().chars = bytes;
            spans.push_back(PieceSpan{});
            spans.back().piece.from = at;
            spans.back().after = after;
            bytes = 0;
        };
        // Between paragraphs p - 1 and p. Never under a heading or between a paragraph and the list it leads into: the
        // whole entry sets those closer than a paragraph's gap (spaceAbove, chatGapAbove), and a piece's gap is a
        // paragraph's, so a cut there would move every word after it (window_functional_long_entries).
        const auto breakable = [&](std::size_t p) {
            const auto& a = paragraphs[p - 1];
            const auto& b = paragraphs[p];
            return a.image.empty() && b.image.empty() && !quotedParagraph(a) && !quotedParagraph(b) &&
                chatGapAbove(paragraphs, p) == ChatGap::Paragraph;
        };
        for (std::size_t p = 0; p < paragraphs.size(); ++p) {
            const auto& paragraph = paragraphs[p];
            const std::uint32_t size = paragraphBytes(paragraph);
            if (p > 0 && bytes > 0 && bytes + size > kPieceBytes && breakable(p))
                cut(EntryCut{std::uint32_t(p), 0}, paragraph.depth && paragraphs[p - 1].depth ? kItemAfterListItem : kItemAfterParagraph);
            ++spans.back().lines;
            if (size <= kPieceBytes || !paragraph.image.empty() || quotedParagraph(paragraph) ||
                    (paragraph.depth && paragraph.tableRows.empty())) {
                bytes += size;
                continue;
            }
            if (!paragraph.tableRows.empty()) {
                // Between rows, the header row in the first piece.
                for (std::size_t r = 0; r < paragraph.tableRows.size(); ++r) {
                    std::uint32_t row = 0;
                    for (const auto& c : paragraph.tableRows[r])
                        for (const auto& run : c.runs) row += std::uint32_t(run.text.size());
                    if (r > 1 && bytes + row > kPieceBytes) cut(EntryCut{std::uint32_t(p), std::uint32_t(r)}, kItemFlush);
                    bytes += row;
                    ++spans.back().lines;
                }
                continue;
            }
            // A code block after a line feed; prose after a space, in a run that is plain text (no code, no link).
            std::uint32_t at = 0;
            for (const auto& run : paragraph.runs) {
                const std::string_view text = run.text;
                const bool plain = paragraph.codeBlock || (!run.inlineCode && run.href.empty());
                for (std::size_t c = 0; c < text.size(); ++c) {
                    ++bytes;
                    const char ch = text[c];
                    if (paragraph.codeBlock && ch == '\n') ++spans.back().lines;
                    const bool edge = paragraph.codeBlock ? ch == '\n' : ch == ' ';
                    // Not the paragraph's last byte, so no piece is empty.
                    if (plain && edge && bytes >= kPieceBytes && at + c + 1 < size)
                        cut(EntryCut{std::uint32_t(p), std::uint32_t(at + c + 1)}, kItemFlush);
                }
                at += std::uint32_t(text.size());
            }
        }
        spans.back().chars = bytes;
        for (std::uint32_t n = 0; n < spans.size(); ++n) {
            spans[n].piece.index = n;
            spans[n].piece.count = std::uint32_t(spans.size());
        }
        return spans;
    }

    // Cuts the long entry that item `i` stands for (EntryPiece::count 0) into its pieces, an item each (piecesOf), or
    // marks it whole. The items after it move along, and so do the overscan's free items (TranscriptItems::held).
    // The last item, if it is a piece of an entry, made that whole entry again, one item not to be cut (EntryPiece):
    // what goes on its block (Entry::continues) is about to join it, and pieces are cut from one entry's text.
    static void uncutItem(TranscriptItems& items) {
        if (items.pieces.empty()) return;
        const EntryPiece last = items.pieces.back();
        const std::size_t first = items.first.size() - 1 - (last.count > 1 ? last.index : 0);
        std::uint32_t lines = 0, chars = 0;
        for (std::size_t j = first; j < items.first.size(); ++j) { lines += items.lines[j]; chars += items.chars[j]; }
        const std::size_t size = first + 1;
        items.first.resize(size);
        items.count.resize(size);
        items.lines.resize(size);
        items.chars.resize(size);
        items.height.resize(size);
        items.continues.resize(size);
        items.pieces.resize(size);
        items.lines.back() = lines;
        items.chars.back() = chars;
        items.height.back() = 0;
        items.pieces.back() = EntryPiece{};
        std::erase_if(items.held, [&](std::uint32_t h) { return h >= size; });
        std::erase_if(items.declared, [&](const auto& d) { return d.first >= size; });
    }

    void cutItem(const Tab& tab, TranscriptItems& items, std::size_t i) {
        auto spans = piecesOf(tab, items.first[i]);
        if (spans.size() == 1) {
            items.pieces[i] = EntryPiece{};
            return;
        }
        const std::uint32_t entry = items.first[i];
        const std::uint8_t continues = items.continues[i];
        const std::size_t more = spans.size() - 1;
        const auto at = [&](auto& v) { return v.begin() + std::ptrdiff_t(i); };
        items.first.insert(at(items.first), more, entry);
        items.count.insert(at(items.count), more, 1);
        items.lines.insert(at(items.lines), more, 0);
        items.chars.insert(at(items.chars), more, 0);
        items.height.insert(at(items.height), more, 0.f);
        items.continues.insert(at(items.continues), more, kItemAfterEntry);
        items.pieces.insert(at(items.pieces), more, EntryPiece{});
        for (std::size_t p = 0; p < spans.size(); ++p) {
            items.lines[i + p] = spans[p].lines;
            items.chars[i + p] = spans[p].chars;
            items.height[i + p] = 0;
            items.continues[i + p] = p == 0 ? continues : spans[p].after;
            items.pieces[i + p] = spans[p].piece;
        }
        for (auto& held : items.held)
            if (held > i) held += std::uint32_t(more);
        for (auto& declared : items.declared)
            if (declared.first > i) declared.first += std::uint32_t(more);
    }

    // The heights of the items the last round declared, from the last layout, with the gap after each; and the
    // column's width. After a change of the text scale every height is laid out again.
    void measure(TranscriptItems& items, bool switched) {
        if (items.steps != look.textSteps) {
            std::fill(items.height.begin(), items.height.end(), 0.0f);
            items.steps = look.textSteps;
        }
        if (!switched && items.column != kPrLayoutNodeNone) {
            PrRect c = prLayoutRectToPx(prLayoutNodeBounds(tree, items.column, PrLayoutCoordinates_Layout));
            if (c.right - c.left >= 1)
                items.width = c.right - c.left;
            for (const auto& [item, node] : items.declared) {
                PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Layout));
                if (item < items.height.size() && r.bottom - r.top > 0)
                    items.height[item] = r.bottom - r.top + gapAfter(items, item);
            }
        }
        // The first round of a frame keeps what the previous frame declared (its last round's), the overscan's free
        // items; a tab not built in the previous frame holds none.
        if (view.frameSerial != items.builtFrame) {
            items.held.clear();
            if (!switched && items.builtFrame != 0 && items.builtFrame + 1 == view.frameSerial)
                for (const auto& d : items.declared) items.held.push_back(d.first);
            std::sort(items.held.begin(), items.held.end());
            items.builtFrame = view.frameSerial;
        }
        items.declared.clear();
        if (items.width < 1)
            items.width = view.extent.x * look.prompt.width / 100;
    }

    // The gap below an item: the column's, an entry's, or a paragraph's where the next item continues its reply
    // (TranscriptItems::continues), which stands that much higher (Part::ContinuedReply).
    float gapAfter(const TranscriptItems& items, std::size_t i) const { return gapAbove(items, i + 1); }
    // The gap above an item: an entry's, a paragraph's where it continues its reply or its entry after a
    // paragraph, a list's between two items of a list, none inside a paragraph (TranscriptItems::continues).
    float gapAbove(const TranscriptItems& items, std::size_t i) const {
        switch (i < items.continues.size() ? items.continues[i] : kItemAfterEntry) {
            case kItemContinuesReply:
            case kItemAfterParagraph: return look.ui.line_pitch * k();
            case kItemAfterListItem: return look.ui.line_pitch * k() * look.transcriptStyle.listItemGapLines;
            case kItemFlush: return 0;
            default: return look.ui.entry_gap * k();
        }
    }
    static bool continues(const TranscriptItems& items, std::size_t i) {
        return i < items.continues.size() && items.continues[i] == kItemContinuesReply;
    }

    // An item's height with the gap after it: as last laid out, or an estimate from its text until it is.
    float heightOf(const TranscriptItems& items, std::size_t i, const Tab& tab) const {
        if (items.height[i] > 0)
            return items.height[i];
        const float s = k();
        const float gap = gapAfter(items, i);
        const EntryKind kind = tab.transcript[items.first[i]].kind;
        if (kind == EntryKind::Tool) {   // a work group shows at most workLines() lines
            const float lines = float(std::min(items.count[i], workLines()));
            return lines * look.ui.tool_pitch * s + ((lines - 1) * look.transcriptStyle.toolGap + 2 * look.transcriptStyle.captionPaddingY) * s + gap;
        }
        // Characters of the body face are about half its size wide.
        const float perChar = 0.5f * look.ui.body_size * s;
        const float maxPercent = kind == EntryKind::Person ? look.ui.person_bubble_max_percent : look.ui.bubble_max_percent;
        const float width = std::max(items.width * maxPercent / 100 - 2 * look.ui.bubble_padding_x * s, 1.0f);
        const float pad = 2 * look.ui.bubble_padding_y * s;
        const float rows = float(items.lines[i]) + std::floor(float(items.chars[i]) * perChar / width);
        return rows * look.ui.line_pitch * s + pad + gap;
    }

    // Declares the items from the scroll's `offset` (or the end) and up to a screen either side of the `viewport`, the
    // spacers for the items before and after them, and keeps which items it declared for the next round to measure.
    // With `fromTop` the items start at the one at `offset`, none above it: where the view stands again after a change of
    // hide mode (View::hideAnchors), the item there is placed exactly where the heights say, whatever the layout of the
    // items above it would make of their estimates.
    void declareItems(PrLayoutNode column, const Tab& tab, TranscriptItems& items, bool atEnd,
            float offset, float viewport, float columnInset, bool fromTop = false) {
        if (items.first.empty())
            return;
        std::size_t first = 0;
        std::size_t end = 0;
        float above = 0;        // the items before `first`, px
        float below = 0;        // the items from `end` on, px
        // A long entry not yet cut that the items take in is cut into its pieces (cutItem), and the items found again.
        for (bool cut = true; cut;) {
            const std::size_t n = items.first.size();
            first = 0;
            end = n;
            above = below = 0;
            // The overscan, beyond the items in sight, takes on the items the previous frame declared and others up to
            // kOverscanBytes of text a frame (TranscriptItems::held); the rest of it follows on the next frames. A window
            // that counts no frames takes it all at once.
            std::uint32_t budget = view.frameSerial != 0 ? kOverscanBytes : ~std::uint32_t(0);
            const auto overscan = [&](std::size_t i) {
                if (std::binary_search(items.held.begin(), items.held.end(), std::uint32_t(i))) return true;
                if (items.chars[i] > budget) return false;
                budget -= items.chars[i];
                return true;
            };
            if (atEnd) {
                // From the newest back, a screen in sight, then a second screen's worth of overscan above it.
                float acc = 0;
                first = n;
                while (first > 0 && acc < viewport) {
                    --first;
                    acc += heightOf(items, first, tab);
                }
                while (first > 0 && acc < 2 * viewport && overscan(first - 1)) {
                    --first;
                    acc += heightOf(items, first, tab);
                }
                for (std::size_t i = 0; i < first; ++i)
                    above += heightOf(items, i, tab);
            } else {
                const float top = fromTop ? offset : offset - viewport;
                const float bottom = offset + 2 * viewport;
                float y = columnInset;
                first = n;
                end = n;
                for (std::size_t i = 0; i < n; ++i) {
                    const float h = heightOf(items, i, tab);
                    if (first == n && y + h > top) {
                        first = i;
                    }
                    if (first != n && y > bottom) {
                        end = i;
                        break;
                    }
                    if (first == n) {
                        above += h;
                    }
                    y += h;
                }
                // No item reaches the top (the offset is past the content, as when it shrank): the last item is declared,
                // and the spacer above stands for the items before it only.
                if (first == n) {
                    first = n - 1;
                    above -= heightOf(items, first, tab);
                }
                // The overscan below the view (the items that start under its bottom), as far as it may go this frame. The
                // overscan above stays whole: an item there laid out later would change its height above the view.
                float at = columnInset + above;
                for (std::size_t i = first; i < end; ++i) {
                    if (i > first && at >= offset + viewport && !overscan(i)) {
                        end = i;
                        break;
                    }
                    at += heightOf(items, i, tab);
                }
                for (std::size_t i = end; i < n; ++i)
                    below += heightOf(items, i, tab);
            }
            cut = false;
            for (std::size_t i = end; i-- > first;) {
                if (items.pieces[i].count == 0) {
                    cutItem(tab, items, i);
                    cut = true;
                }
            }
        }
        const std::size_t n = items.first.size();
        const uint64_t base = uint64_t(tab.id) << 8;
        // A spacer is followed by the column's gap, as an item is: its own height leaves that out. Before an item that
        // continues the reply above it (hide mode), the gap in the heights is a paragraph's, which the item's own
        // margin makes of the column's.
        if (first != 0)
            spacer(column, prHashMixKeys(base | 1, 0), above - gapAfter(items, first - 1));
        for (std::size_t i = first; i < end; ++i)
            items.declared.emplace_back(uint32_t(i), declareItem(column, tab, items, i, base));
        if (end != n)
            spacer(column, prHashMixKeys(base | 1, 1), below - gapAfter(items, end - 1));
    }

    // This round, the AI's text still growing goes on the block of the last item, which draws it (declareItem).
    bool growingJoins = false;

    void spacer(PrLayoutNode column, PrUiKey key, float height) {
        PrLayoutNode node = element(column, Part::Spacer, 0, key);
        PrKitPlace place{};
        place.height = prKitPx(std::max(height, 0.0f));
        prKitPlace(kit, node, place);
    }

    void glyphLight(PrLayoutNode leaf, size_t start, const View::GlyphTrail& trail, unsigned color) {
        const auto end = start + prLayoutNodeText(tree, leaf).size;
        const auto& style = look.transcriptStyle;
        const double peak = std::clamp(prUiDisplay(ui).headroom, 1.f, style.glyphPeak);
        if (peak <= 1 || prUiUserPreferences(ui).reducedMotion) return;
        std::vector<PrLayoutHighlight> highlights;
        for (const auto& range : trail.ranges) {
            if (range.start >= end || range.end <= start) continue;
            const double t = std::clamp(1 - (view.time - range.birth) / style.glyphSeconds, 0.0, 1.0);
            if (t == 0) continue;
            const double gain = std::round(128 * (1 + (peak - 1) * t * t)) / 128;
            PrLayoutHighlight h{};
            h.start = uint32_t(std::max(range.start, start) - start);
            h.end = uint32_t(std::min(range.end, end) - start);
            h.color = prColor16FromColor(linearGain(rgb(color), gain));
            highlights.push_back(h);
        }
        if (highlights.empty()) return;
        const size_t n = highlights.size();
        highlights.resize(n + prLayoutNodeHighlights(tree, leaf, nullptr, 0));
        if (highlights.size() > n)
            prLayoutNodeHighlights(tree, leaf, highlights.data() + n, uint32_t(highlights.size() - n));
        // A reconciled leaf can still hold last frame's light. Keep only selection/IME decorations.
        highlights.erase(std::remove_if(highlights.begin() + n, highlights.end(), [](const auto& h) {
            return h.background.a == 0 && h.underline.a == 0;
        }), highlights.end());
        prLayoutTreeFrameSetHighlights(tree, leaf, highlights.data(), uint32_t(highlights.size()));
        view.energyAnimating = true;
    }

    void lightNewText(View::GlyphTrail& trail, std::string_view text, size_t start, size_t end) {
        if (start >= end || prUiDisplay(ui).headroom <= 1 || prUiUserPreferences(ui).reducedMotion ||
                look.transcriptStyle.glyphPeak <= 1) return;
        // Bound the work for a large paste or stream packet, keeping grapheme clusters intact.
        const size_t stride = (end - start + 15) / 16;
        const double stagger = look.transcriptStyle.glyphStagger;
        for (size_t at = start; at < end;) {
            const size_t first = at;
            do { at = prUnicodeGraphemeNext(sv(text), at); } while (at < end && at - first < stride);
            const double age = std::min(stagger, double(first - start) * look.ui.glyph_birth_spacing);
            trail.ranges.push_back({first, at, view.time + age});
        }
    }

    void expire(View::GlyphTrail& trail) {
        std::erase_if(trail.ranges, [&](const auto& range) {
            return view.time - range.birth >= look.transcriptStyle.glyphSeconds;
        });
    }

    // An image a reply names by its path (reply_images.h): the picture the server sent, or one line in the notice's
    // tone that says what it waits for or why it is not shown; never nothing.
    void replyImage(PrLayoutNode parent, const Tab& tab, const ChatParagraph& paragraph, std::size_t index) {
        auto line = [&](const std::string& text, PrKitTone tone) {
            auto appearance = textStyle(PrKitTextRole_BodySmall, tone);
            appearance.wrap = PrKitWrap_Wrap;
            view.selection.paragraph(label(parent, text, appearance),
                prColor16FromColor(faded(rgb(look.prompt.selection), look.ui.transcript_selection_opacity)));
        };
        const auto& words = look.words;
        const std::string named = paragraph.alt.empty() ? paragraph.image :
            uiFormat(words.image_named, {{"alt", paragraph.alt}, {"path", paragraph.image}});
        if (index >= ReplyImages::kMaxPerMessage) {
            if (index == ReplyImages::kMaxPerMessage)
                line(uiFormat(words.image_more, {{"count", std::to_string(ReplyImages::kMaxPerMessage)}}), kNoticeTone);
            return;
        }
        const std::uint64_t session = view.sessionOf ? view.sessionOf(tab) : 0;
        if (session == 0) {
            line(uiFormat(words.image_no_session, {{"image", named}}), kNoticeTone);
            return;
        }
        const ImageRef ref{session, paragraph.image};
        const ImageSlot& slot = view.images.want(ref, view.imageFrame);
        if (slot.state == ImageState::Wanted || slot.state == ImageState::Fetching) {
            line(uiFormat(words.image_waiting, {{"image", named}}), kStatusTone);
            return;
        }
        if (slot.state == ImageState::Refused) {
            line(uiFormat(words.image_not_shown, {{"image", named}, {"reason", slot.why}}), kNoticeTone);
            return;
        }
        auto& held = view.pictures[ref];
        PrLayoutNode box = kPrLayoutNodeNone;
        if (!picture(parent, held, slot.bytes, slot.facts,
                prHashMixKeys(std::hash<std::string>{}(paragraph.image), session), PrKitAlign_Start, replyRoom(tab), &box))
            line(uiFormat(words.image_not_shown, {{"image", named}, {"reason", pictureError(held)}}), kNoticeTone);
        else if (box != kPrLayoutNodeNone)
            imageMarks(box, ClipImage{paragraph.image, paragraph.alt, slot.bytes, slot.facts});
    }

    // A reply's image drawn: declared to the selection in its place among the paragraphs (a double-click quotes it, a
    // drag across it takes it, a right press or a long press copies it: issue #1098), and drawn over, inside its own
    // frame alone, with the selection's tint while a selection holds it and the copy's flash while it flashes
    // (ui_style image_copy_flash_ms and image_copy_flash_opacity, ui_colors image_copy_flash): nothing outside the
    // image's frame changes and nothing moves.
    void imageMarks(PrLayoutNode box, ClipImage image) {
        const bool selected = view.selection.image(box, std::move(image));
        const auto& ui = look.ui;
        const bool copied = box == view.flashBox;
        const float flash = copied
            ? imageFlashOpacity(view.time - view.flashStart, ui.image_copy_flash_ms / 1000.0, ui.image_copy_flash_opacity)
            : 0.f;
        if (copied && view.time - view.flashStart < ui.image_copy_flash_ms / 1000.0)
            view.energyAnimating = true;    // the next frames, until the flash has gone
        if (!selected && flash <= 0) return;
        {
            // The marks stand on the image's frame: it holds them (position relative moves nothing).
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, box));
            auto boxStyle = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            boxStyle.position = PrLayoutPosition_Relative;
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &boxStyle);
            prLayoutTreeFrameSetStyle(tree, box, prLayoutStyleIntern(tree, &record));
        }
        const auto mark = [&](std::string_view name, PrColor color) {
            const auto node = prUiElement(this->ui, box, prHashString(sv(name), 0), style(this->ui, look, Part::SelectorLayer), 0);
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
            auto& group = record.groups[PrLayoutGroup_Decoration];
            auto decoration = prLayoutDecorationStyleRecord(tree, group);
            decoration.background = prColor16FromColor(color);
            group = prLayoutDecorationStyleIntern(tree, &decoration);
            prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
        };
        if (selected) mark("image-selected", faded(rgb(look.prompt.selection), look.ui.transcript_selection_opacity));
        if (flash > 0) mark("image-copy-flash", faded(rgb(look.colors.image_copy_flash), flash));
    }

    enum class PictureState { Loading, Ready, Failed };

    // A picture of `bytes`, its load (PictureLoads: open, decode, upload, all off the frame thread) started the first
    // time; Loading until it ends, then Ready or Failed (pictureError says why).
    PictureState openPicture(View::Picture& picture, const std::shared_ptr<const std::string>& bytes) {
        if (!picture) picture = view.pictureLoads.want(bytes, prKitTextures(kit));
        if (!picture) return PictureState::Failed;
        if (!picture->done) return PictureState::Loading;
        return picture->source != nullptr ? PictureState::Ready : PictureState::Failed;
    }

    std::string pictureError(const View::Picture& picture) const {
        return uiFormat(look.words.image_undecodable, {{"status", picture ? picture->error : std::string()}});
    }

    // An image's size, its ratio kept: as wide as `room` (the width its message has) where the image has the pixels
    // for it, never wider than its own pixels at the display's ratio (no image is drawn larger than it is), and at most
    // 480 tall at the text scale (Glenn, 2026-12-01: "no point having an image smaller than the space available, if it is
    // actualyl larger than that... use it").
    PrVec2 pictureSize(const ImageFacts& facts, float room) const {
        const float ratio = std::max(1.f, prUiDisplay(ui).pixelRatio);
        float w = std::min(float(facts.width) / ratio, std::max(room, 1.f));
        float h = w * float(facts.height) / float(facts.width);
        if (h > 480 * k()) {
            h = 480 * k();
            w = h * float(facts.width) / float(facts.height);
        }
        return {std::max(w, 1.f), std::max(h, 1.f)};
    }

    // The width an AI reply's prose wraps at: reply_measure characters (about half an em each), never wider than the
    // reply's share of the column (reply_width) less `indent` (a list item's gutter, a quote's bar): the measure narrows
    // a long line, it never widens a reply past two thirds. Tables, images, tools, notices and code blocks keep reply_width.
    // The column is read off the last layout; before there is one (its width is zero) it is the window's prompt share.
    float replyMeasureWidth(const Tab* tab, float indent = 0) {
        const float em = kit->theme.types[PrKitTextRole_Body].size;
        const float wanted = std::max(1.f, look.transcriptStyle.replyMeasure) * 0.5f * em;
        float column = tab ? itemsOf(*tab).width : 0;
        if (column < 1) column = view.extent.x * look.prompt.width / 100.f;
        const float panelPadding = look.transcriptStyle.conversationPanel ? leftEdgeInset(look, k()) + look.ui.bubble_padding_x * k() : 0;
        const float room = std::max(1.f, (column - panelPadding) * look.transcriptStyle.replyWidth / 100.f - indent);
        return std::min(wanted, room);
    }

    // From a reply's left edge to a paragraph's text: a list item's indent and marker gutter, a quote's bar and gap.
    float proseIndent(const ChatParagraph& paragraph, bool quoted) {
        float indent = quoted ? quoteLook().indent : 0;
        if (paragraph.depth) {
            const float em = kit->theme.types[PrKitTextRole_Body].size;
            indent += em * (look.ui.list_column_em * (paragraph.ancestorColumns + paragraph.markerColumns) +
                paragraph.depth * look.transcriptStyle.listGap);
        }
        return indent;
    }

    // An AI reply's paragraphs and bullets wrap at the measure (replyMeasureWidth).
    void placeReplyMeasure(PrLayoutNode text, const Tab* tab, float indent = 0) {
        const float width = replyMeasureWidth(tab, indent);
        prKitPlace(kit, text, {
            .width = prKitPx(width),
            .minWidth = prKitPx(width),
            .maxWidth = prKitPx(width),
            .flex = PrKitFlex_Fixed,
        });
    }

    // The width an AI's reply has for an image: its share of the column, as its text wraps at (tableWholeWordColumns).
    float replyRoom(const Tab& tab) {
        const float panelPadding = look.transcriptStyle.conversationPanel ? leftEdgeInset(look, k()) + look.ui.bubble_padding_x * k() : 0;
        return (itemsOf(tab).width - panelPadding) * look.transcriptStyle.replyWidth / 100;
    }

    // The width inside a person's bubble at its widest (Part::PersonBubble's max-width, less its padding either side):
    // an image as wide as that fills the bubble's text width whatever the text.
    float personRoom(const Tab& tab) {
        float entry = itemsOf(tab).width;
        if (look.transcriptStyle.conversationPanel)
            entry -= leftEdgeInset(look, k()) + caretInset(look.prompt, -look.prompt.caretOffsetY, k());
        return entry * look.ui.person_bubble_max_percent / 100 - 2 * look.ui.bubble_padding_x * k();
    }

    // The border-box max-width of a sent bubble, balanced over all its lines at once: the one width that balances all
    // its paragraphs best (Glenn, 2026-12-02: "what width balances all paras best", "the most aesthetically pleasing
    // wrap", "considering all lines", "Just balance the text out nicely. the end!"), a quote's lines with the rest
    // (Glenn, 2026-12-03, of a quote that wrapped to a full line and "stopped." alone: "I have no problem if you
    // reformat a quote so it fits, balances whatever."). Each paragraph is measured as the bubble draws it: its text
    // without the Markdown that marks it, in its face, in the room its indent leaves (a quote's bar and gap, a list's
    // gutter), so a quote's lines are broken at the bubble's width less the bar. It applies whenever some paragraph
    // wraps, however many lines it takes (Glenn, 2026-12-02: "you should wholistically balance the whole thing."; until
    // 2026-12-03 a paragraph of five lines or more kept the cap and could end in one word alone). Zero keeps the cap: no
    // paragraph wraps, a code block, table or image, or a word already wider than its room (that wrap still splits
    // inside the word). Measured
    // once per text, face and room (View::balancedWidths): a round that draws the bubble again makes no text layout.
    float balancedSentMaxWidth(const Tab& tab, std::string_view text) {
        if (text.empty()) return 0;
        const float pad = look.ui.bubble_padding_x * k();
        const float innerCap = personRoom(tab);
        if (innerCap <= 1) return 0;
        const auto role = look.transcriptStyle.personBold ? PrKitTextRole_Strong : PrKitTextRole_Body;
        PrTextFont* font = kit->fonts[role];
        PrTextFont* quoteFont = kit->fonts[quoteRole()];
        if (!font || !quoteFont) return 0;
        const bool hasQuote = text.starts_with('>') || text.find("\n>") != std::string_view::npos;
        const float quoteIndent = hasQuote ? quoteLook().indent : 0;
        std::string key;
        key.reserve(text.size() + 48);
        const auto face = prTextFontStyle(font);
        key.append(reinterpret_cast<const char*>(&font), sizeof font);
        key.append(reinterpret_cast<const char*>(&quoteFont), sizeof quoteFont);
        key.append(reinterpret_cast<const char*>(&face.size), sizeof face.size);
        key.append(reinterpret_cast<const char*>(&face.weight), sizeof face.weight);
        key.append(reinterpret_cast<const char*>(&innerCap), sizeof innerCap);
        key.append(reinterpret_cast<const char*>(&pad), sizeof pad);
        key.append(reinterpret_cast<const char*>(&quoteIndent), sizeof quoteIndent);
        key.append(text);
        if (const auto found = view.balancedWidths.find(key); found != view.balancedWidths.end()) return found->second;
        const float width = measureBalancedWidth(text, font, quoteFont, quoteIndent, innerCap, pad);
        if (view.balancedWidths.size() >= 512) view.balancedWidths.clear();
        view.balancedWidths.emplace(std::move(key), width);
        return width;
    }

    float measureBalancedWidth(std::string_view source, PrTextFont* font, PrTextFont* quoteFont, float quoteIndent,
                               float innerCap, float pad) {
        if (!view.windowShaper && !fallbackTabShaper)
            fallbackTabShaper.reset(prTextShaperCreate(PrTextShaperBackend_Default));
        auto* shaper = view.windowShaper ? view.windowShaper : fallbackTabShaper.get();
        if (!shaper) return 0;
        if (!tabLayout) tabLayout.reset(prTextLayoutCreate());
        // The paragraphs as the bubble draws them (message): the person's text keeps its line feeds; a quote's text is
        // in the quote's face and stands after its bar and gap; a list item's after its gutter.
        struct Paragraph { std::string text; PrTextFont* font; float indent; };
        std::vector<Paragraph> paragraphs;
        const auto em = kit->theme.types[PrKitTextRole_Body].size;
        for (const auto& p : view.markdown.get(source, true)) {
            if (!p.image.empty() || !p.tableRows.empty() || p.codeBlock) return 0;
            Paragraph out{{}, font, 0};
            bool quoted = false;
            for (const auto& run : p.runs) {
                if (&run == &p.runs.front() && run.decoration && run.text.starts_with("│ ")) {
                    quoted = true;
                    out.text.append(std::string_view(run.text).substr(std::string_view("│ ").size()));
                } else {
                    out.text.append(run.text);
                }
            }
            if (quoted) { out.font = quoteFont; out.indent += quoteIndent; }
            if (p.depth)
                out.indent += em * (look.ui.list_column_em * float(p.ancestorColumns + p.markerColumns) +
                    float(p.depth) * look.transcriptStyle.listGap);
            while (!out.text.empty() && (out.text.back() == '\n' || out.text.back() == ' ')) out.text.pop_back();
            if (!out.text.empty()) paragraphs.push_back(std::move(out));
        }
        if (paragraphs.empty()) return 0;
        // Each paragraph is shaped once and broken at each width from that shaping, as a text layout breaks it
        // (prTextLayoutSet: prTextShapingBreakLine from each line's start; a line's width its content's, without the line
        // feed and the spaces that end it): the same lines, without shaping the whole text again for each of up to 64
        // widths, which cost a window's first frame at the studio's size 7 ms of its 11 over a long history
        // (docs/frame-budget.md, the audit of 2026-12-02).
        using Shaping = std::unique_ptr<PrTextShaping, decltype(&prTextShapingDestroy)>;
        std::vector<Shaping> shapings;
        {
            std::unique_ptr<PrTextShapingScratch, decltype(&prTextShapingScratchDestroy)> scratch{
                prTextShapingScratchCreate(), prTextShapingScratchDestroy};
            const PrTextFeatureSetDesc plain{};
            PrTextFeatureSet* features = prTextFeatureSetCreate(&plain);
            for (const auto& p : paragraphs) {
                shapings.emplace_back(prTextShapingCreate(), prTextShapingDestroy);
                const PrTextPiece piece{.kind = PrTextPieceKind_Text, .end = static_cast<uint32_t>(p.text.size()),
                    .font = p.font, .features = features};
                const PrTextShapingDesc desc{.text = sv(p.text), .pieces = &piece, .pieceCount = 1, .shaper = shaper};
                prTextShapingSet(shapings.back().get(), &desc, scratch.get());
                ++view.typesetLayouts;
            }
            prTextFeatureSetRelease(features);
        }
        // A line of the bubble: its width from the bubble's text edge (its indent and its content), and whether it ends
        // a run of lines (a paragraph's last, or one a line feed ends).
        struct Line { float width; bool last; };
        std::vector<Line> wrapped;
        const auto linesAt = [&](float width) {
            wrapped.clear();
            for (std::size_t n = 0; n < paragraphs.size(); ++n) {
                const auto& p = paragraphs[n];
                const std::string_view text = p.text;
                const auto bytes = static_cast<uint32_t>(text.size());
                const float room = width - p.indent;
                for (uint32_t first = 0;;) {
                    const PrTextShapingLine line{.start = first, .end = bytes};
                    const uint32_t end = prTextShapingBreakLine(shapings[n].get(), sv(text), &line,
                        room > 0 ? room : std::numeric_limits<float>::infinity(), nullptr);
                    uint32_t content = end;
                    while (content > first && (text[content - 1] == '\n' || text[content - 1] == ' ')) --content;
                    const PrTextShapingLine drawn{.start = first, .end = content};
                    const bool last = end >= bytes || end == first || text[end - 1] == '\n';
                    wrapped.push_back(Line{p.indent + prTextShapingLineWidth(shapings[n].get(), &drawn), last});
                    if (end >= bytes || end == first) break;
                    first = end;
                }
            }
            return static_cast<uint32_t>(wrapped.size());
        };
        // The line count first, and each run's from the same breaking: a bubble with no run that wraps is settled by one.
        // A run that takes five lines or more at the cap is a long run, weighed as below at every width tried.
        const uint32_t lines = linesAt(innerCap);
        uint32_t most = 0, run = 0;
        std::vector<bool> longRun;
        for (uint32_t i = 0; i < lines; ++i) {
            most = std::max(most, ++run);
            if (wrapped[i].last) { longRun.push_back(run > 4); run = 0; }
        }
        if (most < 2) return 0;
        // The widest word, from the bubble's text edge: no width narrower than it is tried.
        float longest = 0;
        for (const auto& p : paragraphs) {
            const std::string_view text = p.text;
            for (size_t i = 0; i < text.size();) {
                size_t j = i;
                while (j < text.size() && text[j] != ' ' && text[j] != '\n' && text[j] != '\t') ++j;
                if (j > i) {
                    const PrTextLayoutDesc desc{.text = sv(text.substr(i, j - i)), .font = p.font, .shaper = shaper};
                    prTextLayoutSet(tabLayout.get(), &desc);
                    ++view.typesetLayouts;
                    longest = std::max(longest, p.indent + prTextLayoutExtent(tabLayout.get()).x);
                }
                i = j < text.size() ? j + 1 : j;
            }
        }
        if (longest > innerCap + 0.5f) return 0;
        // The wraps the text can take at one width, widest first: a wrap changes only when the width drops below its
        // widest line, so each step sets the text half a pixel under the last wrap's widest line, down to half the cap
        // or a word that would split. A narrower width may give a paragraph more lines: that is fine when the whole
        // reads better (Glenn, 2026-12-02: "Just balance the text out nicely. the end!"). Each wrap is costed at its
        // own width (its widest line), over every line of every run that wraps, a quote's as any other's: the room
        // each line leaves as a share of that width, squared, the last line's three times over, since a short tail is
        // what looks worst. A line more is a term more, so a narrower wrap wins only when it is more even. One-line
        // runs cost nothing. The cheapest wins; a tie goes to the wider, the fewer lines.
        //
        // A run of five lines and more at the cap is balanced too, bounded so that a long message is not drawn in to make its
        // lines even: only its last line weighs in, and only for the part of its room past two fifths of the width (a
        // last line at least three fifths as wide as the bubble is a good end and costs nothing), so a long run that
        // ends well keeps the cap, and one that would end short takes the widest width that ends it well. Its widths are
        // tried in steps of at least a hundredth of the span from the cap down to its narrowest, so that the wrap
        // changes a long text makes every fraction of a pixel are not walked one by one: at most about a hundred
        // breakings of the text, once per text (balancedWidths). Runs of up to four lines are tried and costed as
        // before.
        float best = innerCap, bestTried = innerCap, bestCost = std::numeric_limits<float>::max();
        float width = innerCap;
        const float narrowest = std::max(longest - 0.5f, innerCap / 2);
        const bool longRuns = most > 4;
        const float stride = longRuns ? (innerCap - narrowest) / 100 : 0.f;
        for (int step = 0; step < 128 && width >= narrowest; ++step) {
            const uint32_t count = linesAt(width);
            float widest = 0;
            for (uint32_t i = 0; i < count; ++i) widest = std::max(widest, wrapped[i].width);
            if (!(widest > 0)) break;
            float cost = 0;
            for (uint32_t i = 0, first = 0, r = 0; i < count; ++i) {
                if (!wrapped[i].last) continue;
                const bool longOne = r < longRun.size() && longRun[r];
                if (i > first)
                    for (uint32_t j = longOne ? i : first; j <= i; ++j) {
                        float room = (widest - wrapped[j].width) / widest;
                        if (longOne) room = std::max(0.f, room - 0.4f);
                        cost += room * room * (j == i ? 3 : 1);
                    }
                first = i + 1;
                ++r;
            }
            if (cost < bestCost) { bestCost = cost; best = widest; bestTried = width; }
            width = std::min(std::min(width, widest) - 0.5f, width - stride);
        }
        // A pixel to spare, so the line the measure fitted fits the layout too (goalFitted), but never past the width the
        // chosen wrap was broken at: a wrap whose widest line is within that pixel of the next one changes there, and the
        // bubble drew a wrap that was never costed (a long run ending on a short line, seen with DejaVu Sans on Linux).
        const float inner = std::min({innerCap, bestTried, std::ceil(best) + 1.f});
        if (inner >= innerCap - 0.5f) return 0;
        return inner + 2 * pad;
    }

    void balanceSentBubble(PrLayoutNode bubble, const Tab& tab, std::string_view text) {
        const float maxWidth = balancedSentMaxWidth(tab, text);
        if (!(maxWidth > 0)) return;
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, bubble));
        auto& group = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, group);
        box.maxWidth = px(maxWidth);
        group = prLayoutBoxStyleIntern(tree, &box);
        prLayoutTreeFrameSetStyle(tree, bubble, prLayoutStyleIntern(tree, &record));
    }

    // The picture at its size (pictureSize), its own bubble: its corners rounded (attachmentCorner) and nothing drawn
    // around it, no fill, no padding and no outline (Glenn, 2026-12-03: "I don't want the image surrounded by a bubble.
    // Just make the image the bubble (no grey). rounded edges are good."). While it loads, an empty box of that size,
    // so that nothing moves when it comes; false if it did not load.
    bool picture(PrLayoutNode parent, View::Picture& picture, const std::shared_ptr<const std::string>& bytes,
                 const ImageFacts& facts, std::uint64_t key, PrKitAlign align, float room,
                 PrLayoutNode* placed = nullptr) {
        const PictureState state = openPicture(picture, bytes);
        if (state == PictureState::Failed) return false;
        const auto [w, h] = pictureSize(facts, room);
        PrKitBoxStyle frame{};
        frame.overflow = PrKitOverflow_Clip;
        frame.place.width = prKitPx(w);
        frame.place.height = prKitPx(h);
        frame.place.maxWidth = prKitPercent(100);
        frame.place.flex = PrKitFlex_Fixed;
        const auto box = prKitBox(kit, parent, {.key = key}, frame);
        roundedClip(box, attachmentCorner(w, h));
        if (state == PictureState::Loading) return true;
        if (placed) *placed = box;
        PrKitImageStyle style{.fit = PrKitImageFit_Contain, .alignX = align};
        style.place.width = prKitPercent(100);
        style.place.height = prKitPercent(100);
        style.place.flex = PrKitFlex_Fixed;
        prKitImage(kit, box, {.key = prHashMixKeys(key, 1), .image = picture->source}, style);
        return true;
    }

    // The images a person's message sent as attachments (View::sentPictures), in the order their lines come, ahead of
    // its text: each its own rounded bubble (picture) in the message's entry, above the text's bubble, never inside it,
    // so no grey box holds them. They stand one attachmentSpacing apart and one above the text's bubble, the spacing the
    // pending row keeps (Glenn, 2026-12-03: "same spacing if i paste a second image, it goes to the right."), and line
    // up on the edge the text's bubble stands on. An image is as wide as a person's bubble at its widest where its
    // pixels allow (pictureSize). `keys` is the message as the window sent it (a line per attachment, by its marker
    // while it uploads, by its path in incoming/ once sent); `label` is what the bubble would show (the markers the
    // person's own message was composed with). An image drawn takes its line out of the text, so the bubble never names
    // it; a line whose picture is not held, or did not decode, stays. Returns the text left, for the caller's bubble.
    std::string sentPictures(PrLayoutNode entry, const Tab& tab, const std::string& keys, const std::string& label) {
        if (view.sentPictures.empty()) return label;
        auto split = [](const std::string& text) {
            std::vector<std::string> lines;
            std::size_t start = 0;
            for (;;) {
                const auto end = text.find('\n', start);
                lines.push_back(text.substr(start, end == std::string::npos ? end : end - start));
                if (end == std::string::npos) return lines;
                start = end + 1;
            }
        };
        const auto key = split(keys);
        const auto shown = split(label);
        if (key.size() != shown.size()) return label;
        std::string rest;
        bool first = true;
        PrLayoutNode pictures = kPrLayoutNodeNone;
        const float room = personRoom(tab) + 2 * look.ui.bubble_padding_x * k();
        for (std::size_t i = 0; i < key.size(); ++i) {
            const auto it = view.sentPictures.find({tab.id, key[i]});
            if (it != view.sentPictures.end()) {
                if (pictures == kPrLayoutNodeNone)
                    pictures = prKitBox(kit, entry, {}, {.align = PrKitAlign_End, .gap = attachmentSpacing()});
                if (picture(pictures, it->second.picture, it->second.bytes, it->second.facts,
                        prHashMixKeys(std::hash<std::string>{}(key[i]), tab.id), PrKitAlign_Start, room)) continue;
            }
            if (!first) rest += '\n';
            rest += shown[i];
            first = false;
        }
        if (pictures != kPrLayoutNodeNone && !rest.empty()) {
            PrKitPlace place{};
            place.margin.bottom = attachmentSpacing();
            prKitPlace(kit, pictures, place);
        }
        return rest;
    }

    struct QuoteStyle { bool marks = false; float width = 3; };

    QuoteStyle quoteStyle() const {
        struct Preference {
            std::weak_ptr<policy::Host> host;
            uint64_t generation = 0;
            QuoteStyle style;
        };
        static thread_local Preference last;
        if (!view.application) return {};
        if (last.host.lock() != view.application || last.generation != view.windowApp.layoutGeneration) {
            std::string why;
            const auto marks = view.application->decide({}, "app.quote_marks", "{}", why);
            QuoteStyle settings;
            settings.marks = why.empty() && marks == "true";
            why.clear();
            const auto width = view.application->decide({}, "app.quote_width", "{}", why);
            float points = 0;
            char* end = nullptr;
            points = std::strtof(width.c_str(), &end);
            if (why.empty() && !width.empty() && end == width.c_str() + width.size() &&
                    points >= 0 && points <= 12) settings.width = points;
            last = {view.application, view.windowApp.layoutGeneration, settings};
        }
        return last.style;
    }

    // How a quote looks, wherever it shows: the prompt's rendered quote (promptQuoteBars, promptMarkdown) and a quote in
    // any message of the transcript (quoteBar) take it from here alone, so the two never drift apart (Glenn,
    // 2026-11-30: "Please show them in the same minimal solid | to the left of all the text style (not as a bubble)
    // when pasted into output window as well."). A thin solid bar in the link ink, `quote_style`'s width, its ends
    // round; the quoted text in the muted ink the prompt dims its markup with; the bar this far from the text.
    struct QuoteLook { PrColor16 bar; float barWidth = 1; float barRadius = 0; PrColor16 text; float gap = 0;
        float indent = 0;       // from the block's left edge to its text: the bar and the gap
    };

    // A quote's wrapped lines are closer than the body's: the node's line height becomes the font's size times
    // ui_style quote_line_pitch (Glenn, 2026-11-30: "Less vertical spacing between quote text"), the prompt's, the
    // person's bubble's and the AI's alike. Call on the block of the quote's text and on its spans.
    void quoteLinePitch(PrLayoutNode node) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
        if (!font.font) return;
        font.lineHeight = prLayoutLineHeightPx(prTextFontStyle(font.font).size * look.ui.quote_line_pitch);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &font);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // A face of `family` like `like` (its size and locale) at `weight`, italic or upright, made once (View::madeFaces).
    // Italic is the family's own italic face where the font set has one, else the slant Prax gives every italic role
    // (PrFontStyleFlag_SynthesizeStyle): the same match a reply's emphasis (PrKitTextRole_BodyItalic) gets.
    PrTextFont* madeFace(const PrTextFont* like, const PrFontFamily* family, float weight, bool italic, float size = 0) {
        auto face = prTextFontStyle(like);
        if (size > 0) face.size = size;
        face.weight = weight;
        // Cast: the slopes are an unnamed enum, which MSVC warns of narrowing to PrFontSlope (C4244).
        face.slope = static_cast<PrFontSlope>(italic ? PrFontSlope_Italic : PrFontSlope_Normal);
        std::erase_if(view.madeFaces, [&](const View::MadeFace& f) { return prTextFontSet(f.font.get()) != kit->theme.fonts; });
        for (const auto& f : view.madeFaces) {
            const auto have = prTextFontStyle(f.font.get());
            if (f.family == family && have.size == face.size && have.weight == face.weight && have.slope == face.slope)
                return f.font.get();
        }
        const PrTextFontDesc desc{.set = kit->theme.fonts, .families = family, .familyCount = 1, .style = face,
            .locale = prTextFontLocale(like)};
        view.madeFaces.push_back({family, {prTextFontCreate(&desc), prTextFontRelease}});
        return view.madeFaces.back().font.get();
    }

    // Sets `node`'s font to the UI family's at `weight`, italic or upright (madeFace).
    void setFace(PrLayoutNode node, float weight, bool italic) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto& group = record.groups[PrLayoutGroup_Font];
        auto font = prLayoutFontStyleRecord(tree, group);
        if (!font.font) return;
        font.font = madeFace(font.font, &kit->theme.ui, weight, italic);
        group = prLayoutFontStyleIntern(tree, &font);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // A span's markers out of sight in the prompt (kPromptHidden): still characters of its text, so the caret, a
    // selection and the bytes sent keep them, but set so small they take no room on the line (a hundredth of a point)
    // and no part of its height (no line height of their own), and drawn in no ink.
    void hiddenLook(PrLayoutNode box) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, box));
        auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
        if (!font.font) return;
        font.font = madeFace(font.font, &kit->theme.ui, look.ui.normal_weight, false, 0.01f);
        font.lineHeight = prLayoutLineHeightPx(0);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &font);
        auto colors = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
        colors.color = PrColor16{};
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &colors);
        prLayoutTreeFrameSetStyle(tree, box, prLayoutStyleIntern(tree, &record));
    }

    // Inline code's look, in a bubble and in the prompt alike: the monospace family a little larger than the Mono role
    // (transcript_style.code_size_offset) at its own line height (ui_style code_line_height), padded at its sides, on
    // the code fill with round corners when transcript_style.code_background is on. Call on a span of the Mono role.
    // `chip` off: the face alone, no padding and no fill (a /info value, sessionInfo).
    void inlineCodeLook(PrLayoutNode span, bool chip = true) {
        const auto& style = look.transcriptStyle;
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, span));
        auto& fontGroup = record.groups[PrLayoutGroup_Font];
        auto font = prLayoutFontStyleRecord(tree, fontGroup);
        if (!font.font) return;
        auto face = prTextFontStyle(font.font);
        face.size += style.codeSizeOffset * k();
        if (!view.inlineFont || prTextFontStyle(view.inlineFont.get()).size != face.size ||
                prTextFontSet(view.inlineFont.get()) != kit->theme.fonts) {
            const PrTextFontDesc desc{.set = kit->theme.fonts, .families = &kit->theme.mono,
                .familyCount = 1, .style = face, .locale = prTextFontLocale(font.font)};
            view.inlineFont.reset(prTextFontCreate(&desc));
        }
        font.font = view.inlineFont.get();
        font.lineHeight = prLayoutLineHeightPx(face.size * look.ui.code_line_height);
        fontGroup = prLayoutFontStyleIntern(tree, &font);
        if (!chip) {
            prLayoutTreeFrameSetStyle(tree, span, prLayoutStyleIntern(tree, &record));
            return;
        }
        auto& boxGroup = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, boxGroup);
        padding(box, 0, style.codePadding * k(), 0, style.codePadding * k());
        boxGroup = prLayoutBoxStyleIntern(tree, &box);
        if (style.codeBackground) {
            auto& group = record.groups[PrLayoutGroup_Decoration];
            auto decoration = prLayoutDecorationStyleRecord(tree, group);
            decoration.background = prColor16FromColor(rgb(style.codeFill));
            radius(decoration, style.codeRadius * k());
            group = prLayoutDecorationStyleIntern(tree, &decoration);
        }
        prLayoutTreeFrameSetStyle(tree, span, prLayoutStyleIntern(tree, &record));
    }

    // The quoted text's face: the regular weight, the same as the person's own text. Apart from quoteLook so that a round with no
    // quote does not read the quote style (a policy that has not loaded yet would be cached as the default).
    static PrKitTextRole quoteRole() { return PrKitTextRole_Body; }

    QuoteLook quoteLook() const {
        QuoteLook q;
        q.barWidth = std::max(1.f, quoteStyle().width * k());
        q.barRadius = q.barWidth / 2;
        q.bar = prColor16FromColor(rgb(look.transcriptStyle.linkInk.value_or(look.tabs.selectedFill)));
        q.text = prColor16FromColor(faded(rgb(look.prompt.ink), look.ui.prompt_markup_opacity));
        q.gap = std::max(q.barWidth, (look.prompt.paddingX * k() - q.barWidth) / 2);
        q.indent = q.barWidth + q.gap;
        return q;
    }

    // A quote in the transcript, as the prompt draws one (quoteLook): a row of the bar and the quoted paragraphs beside
    // it, the bar as tall as they are; no box, fill or outline around it. Returns the row; the paragraphs go in the box
    // `quoteBox` makes in it, after any mark the row takes.
    PrLayoutNode quoteBar(PrLayoutNode parent) {
        const auto q = quoteLook();
        const auto row = prKitBox(kit, parent, {}, {.direction = PrKitDirection_Row, .align = PrKitAlign_Stretch,
            .gap = q.gap});
        const auto bar = prKitBox(kit, row, {}, {.place = {.width = prKitPx(q.barWidth), .flex = PrKitFlex_Fixed}});
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, bar));
        auto& group = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, group);
        decoration.background = q.bar;
        radius(decoration, q.barRadius);
        group = prLayoutDecorationStyleIntern(tree, &decoration);
        prLayoutTreeFrameSetStyle(tree, bar, prLayoutStyleIntern(tree, &record));
        return row;
    }

    // The space between a quote and the text, image or table above or below it in a message, the prompt's and every
    // bubble's alike: the space a person's bubble leaves above a quote that starts it (bubble_padding_y), so a quote
    // stands in the same space on every side, never a paragraph's whole blank line (Glenn, 2026-12-01: "This is too
    // much vertical space", and "Can you also have the same spacing, in the prompt window, under the quote. When I
    // double click to paste.").
    float quoteGap() const { return look.ui.bubble_padding_y * k(); }

    // A quote's row in a message's paragraphs (Part::Paragraphs, one line_pitch apart) takes back the part of that gap
    // past quoteGap on the side where something stands next to it (`above`, `below`). Inside the quote its paragraphs
    // keep their own gap. In a bubble (`bubble`, the person's), a quote at the bubble's top or bottom edge stands as far
    // from that edge as a line of the bubble's own text does: the bubble's padding and the half leading a body line has
    // and the quote's closer lines (quote_line_pitch) lack, so the padding is the same on every side with a quote in it
    // (Glenn, 2026-12-03: "This text bubble formatting is wrong.", of a quote standing tighter to the bubble's top than
    // its reply to the bottom).
    void quoteMargins(PrLayoutNode row, bool above, bool below, bool bubble = false) {
        const float back = std::min(0.f, quoteGap() - look.ui.line_pitch * k());
        const float edge = bubble ? std::max(0.f, (look.ui.line_pitch * k() -
            kit->theme.types[PrKitTextRole_Body].size * look.ui.quote_line_pitch) / 2) : 0.f;
        const bool atTop = !above && edge > 0, atBottom = !below && edge > 0;
        if ((back == 0 || (!above && !below)) && !atTop && !atBottom) return;
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, row));
        auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
        if (above && back != 0) box.margin[PrRectSide_Top] = px(back);
        if (below && back != 0) box.margin[PrRectSide_Bottom] = px(back);
        if (atTop) box.margin[PrRectSide_Top] = px(edge);
        if (atBottom) box.margin[PrRectSide_Bottom] = px(edge);
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        prLayoutTreeFrameSetStyle(tree, row, prLayoutStyleIntern(tree, &record));
    }

    // Which of a table's columns wrap at spaces alone, so that no word breaks inside itself. Each column as wide as its
    // longest word, padded and ruled, has to fit the reply's width; while they do not, the column with the longest word
    // lets its words break anywhere, until the rest fit. So a narrow window breaks words only in the columns that must,
    // and the table never runs past the reply's edge.
    static PrKitTextRole tableRole(std::size_t r, PrKitTextRole role) {
        return r != 0 ? role : role == PrKitTextRole_Body ? PrKitTextRole_Strong :
            role == PrKitTextRole_Mono ? PrKitTextRole_MonoStrong : role;
    }
    float tableRoom(const Tab* tab) {
        const float column = tab ? itemsOf(*tab).width : view.extent.x * look.prompt.width / 100;
        const float panelPadding = look.transcriptStyle.conversationPanel ? leftEdgeInset(look, k()) + look.ui.bubble_padding_x * k() : 0;
        return (column - panelPadding) * look.transcriptStyle.replyWidth / 100;
    }
    // Which columns may break their words, from each column's longest word (tableWholeWordColumns).
    std::vector<bool> wholeWordsOf(const std::vector<float>& longest, float room) {
        const float cellEdges = 2 * look.transcriptStyle.captionPaddingX * k() + look.ui.output_border_width * k();
        const float letter = kit->theme.types[PrKitTextRole_Body].size;
        std::vector<bool> whole(longest.size(), true);
        float needed = look.ui.output_border_width * k();
        for (const float w : longest) needed += w + cellEdges;
        while (needed > room) {
            size_t widest = longest.size();
            for (size_t c = 0; c < longest.size(); ++c)
                if (whole[c] && (widest == longest.size() || longest[c] > longest[widest])) widest = c;
            if (widest == longest.size()) break;
            whole[widest] = false;
            needed -= std::max(0.f, longest[widest] - letter);
        }
        return whole;
    }
    // A table's key in View::tableWholeWords and View::tableSizings: its cells' text and roles, the faces they are set in
    // and the room.
    std::string tableKey(const ChatParagraph& paragraph, float room) {
        const auto& rows = paragraph.tableRows;
        const float cellEdges = 2 * look.transcriptStyle.captionPaddingX * k() + look.ui.output_border_width * k();
        const float letter = kit->theme.types[PrKitTextRole_Body].size;
        const auto roleOf = tableRole;
        std::string key;
        const auto put = [&](const auto& value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); };
        put(room);
        put(cellEdges);
        put(letter);
        put(look.ui.output_border_width * k());
        for (const auto role : {PrKitTextRole_Body, PrKitTextRole_Strong, PrKitTextRole_Mono, PrKitTextRole_MonoStrong}) {
            put(kit->fonts[role]);
            if (kit->fonts[role]) put(prTextFontStyle(kit->fonts[role]).size);
        }
        for (size_t r = 0; r < rows.size(); ++r) {
            put(rows[r].size());
            for (const auto& cell : rows[r]) {
                put(cell.runs.size());
                for (const auto& run : cell.runs) {
                    put(roleOf(r, run.role));
                    put(run.text.size());
                    key.append(run.text);
                }
            }
        }
        return key;
    }
    std::vector<bool> tableWholeWordColumns(const ChatParagraph& paragraph, const Tab* tab) {
        const auto& rows = paragraph.tableRows;
        const float room = tableRoom(tab);
        const auto roleOf = tableRole;
        std::string key = tableKey(paragraph, room);
        if (const auto found = view.tableWholeWords.find(key); found != view.tableWholeWords.end()) return found->second;
        std::vector<float> longest(rows.front().size(), 0.f);
        for (size_t c = 0; c < longest.size(); ++c)
            for (size_t r = 0; r < rows.size(); ++r) {
                if (c >= rows[r].size()) continue;
                for (const auto& run : rows[r][c].runs) {
                    const auto role = roleOf(r, run.role);
                    std::string_view text = run.text;
                    while (!text.empty()) {
                        const auto space = text.find_first_of(" \n");
                        longest[c] = std::max(longest[c], menuTextWidth(text.substr(0, space), static_cast<PrKitTextRole>(role)));
                        if (space == text.npos) break;
                        text.remove_prefix(space + 1);
                    }
                }
            }
        const auto whole = wholeWordsOf(longest, room);
        if (view.tableWholeWords.size() >= 64) view.tableWholeWords.clear();
        view.tableWholeWords.emplace(std::move(key), whole);
        return whole;
    }

    // A long table's columns as each of its pieces sizes them (View::TableSizing): each column's widest cell and its
    // longest word, so that two rows of no height holding them give every piece the columns the whole table takes
    // (automatic table layout sizes a column by its cells' widest content and longest word alone). Found without
    // measuring every cell, which would cost the frame that first shows the table what laying it out whole did: the
    // few cells and words with the most bytes in each column are measured, and the widest taken.
    const View::TableSizing& tableSizing(const ChatParagraph& paragraph, const Tab* tab) {
        const auto& rows = paragraph.tableRows;
        const float room = tableRoom(tab);
        std::string key = tableKey(paragraph, room);
        if (const auto found = view.tableSizings.find(key); found != view.tableSizings.end()) return found->second;
        constexpr std::size_t kCandidates = 8;
        const std::size_t columns = rows.front().size();
        View::TableSizing sizing;
        sizing.widest.assign(columns, 0);
        sizing.longest.resize(columns);
        std::vector<float> longest(columns, 0.f);
        for (std::size_t c = 0; c < columns; ++c) {
            // The cells, and the words, with the most bytes.
            std::vector<std::pair<std::size_t, std::uint32_t>> cells;        // bytes, row
            struct Word { std::size_t bytes; std::uint32_t row; PrKitTextRole role; std::string_view text; };
            std::vector<Word> words;
            for (std::size_t r = 0; r < rows.size(); ++r) {
                if (c >= rows[r].size()) continue;
                std::size_t bytes = 0;
                for (const auto& run : rows[r][c].runs) {
                    bytes += run.text.size();
                    std::string_view text = run.text;
                    while (!text.empty()) {
                        const auto space = text.find_first_of(" \n");
                        const auto word = text.substr(0, space);
                        if (!word.empty()) words.push_back(Word{word.size(), std::uint32_t(r), tableRole(r, run.role), word});
                        if (space == text.npos) break;
                        text.remove_prefix(space + 1);
                    }
                }
                cells.emplace_back(bytes, std::uint32_t(r));
                if (words.size() > 4 * kCandidates) {
                    std::partial_sort(words.begin(), words.begin() + kCandidates, words.end(),
                        [](const Word& a, const Word& b) { return a.bytes > b.bytes; });
                    words.resize(kCandidates);
                }
            }
            const auto most = std::min(kCandidates, cells.size());
            std::partial_sort(cells.begin(), cells.begin() + std::ptrdiff_t(most), cells.end(),
                [](const auto& a, const auto& b) { return a.first > b.first || (a.first == b.first && a.second < b.second); });
            float widest = -1;
            for (std::size_t n = 0; n < most; ++n) {
                const auto r = cells[n].second;
                float width = 0;
                for (const auto& run : rows[r][c].runs) width += menuTextWidth(run.text, tableRole(r, run.role));
                if (width > widest) {
                    widest = width;
                    sizing.widest[c] = r;
                }
            }
            const auto fewest = std::min(kCandidates, words.size());
            std::partial_sort(words.begin(), words.begin() + std::ptrdiff_t(fewest), words.end(),
                [](const Word& a, const Word& b) { return a.bytes > b.bytes; });
            for (std::size_t n = 0; n < fewest; ++n) {
                const float width = menuTextWidth(words[n].text, words[n].role);
                if (width > longest[c]) {
                    longest[c] = width;
                    sizing.longest[c] = View::TableSizing::Word{words[n].row, words[n].role, std::string(words[n].text)};
                }
            }
        }
        sizing.whole = wholeWordsOf(longest, room);
        if (view.tableSizings.size() >= 64) view.tableSizings.clear();
        return view.tableSizings.emplace(std::move(key), std::move(sizing)).first->second;
    }

    // Lets the text at `node` break a word only when the word alone is wider than its line (overflow-wrap: break-word),
    // rather than at any character (Kit's wrap, overflow-wrap: anywhere), which lets a table squeeze a column to a
    // letter.
    void breakOnlyLongWords(PrLayoutNode node) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
        font.overflowWrap = PrTextOverflowWrap_BreakWord;
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &font);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // Paints nothing of `node` and takes no pointer, while it keeps its place in the layout.
    void unseen(PrLayoutNode node) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto color = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
        color.visibility = PrLayoutVisibility_Hidden;
        color.pointerEvents = PrLayoutPointerEvents_None;
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &color);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // A table, or of a long table only its rows [rowFrom, rowTo) (a piece of a long entry, EntryPiece): those rows
    // after two of no height that size its columns as the whole table's (tableSizing).
    PrLayoutNode markdownTable(PrLayoutNode parent, const ChatParagraph& paragraph, const Tab* tab, size_t rowFrom = 0,
            size_t rowTo = SIZE_MAX) {
        const auto& rows = paragraph.tableRows;
        if (rows.empty() || rows.front().empty()) return kPrLayoutNodeNone;
        rowTo = std::min(rowTo, rows.size());
        const bool sliced = rowFrom > 0 || rowTo < rows.size();
        const View::TableSizing* sizing = sliced ? &tableSizing(paragraph, tab) : nullptr;
        const auto wholeWords = sizing ? sizing->whole : tableWholeWordColumns(paragraph, tab);
        // A Markdown table is flowing document content. Each row takes the height of its tallest cell. Its columns take
        // the width their content needs (automatic table layout), so a short table stays short and a long one fills the
        // reply and wraps its cells' words, never past the reply's edge.
        auto tableStyle = prLayoutStyleDefault();
        auto box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_Table;
        box.maxWidth = prLayoutLengthPercent(100);
        tableStyle.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        auto flex = prLayoutFlexStyleDefault();
        flex.alignSelf = PrLayoutAlignment_Start;   // in the reply's column, on its start edge at its own width
        tableStyle.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(tree, &flex);
        auto tracks = prLayoutTableStyleDefault();
        tracks.tableLayout = PrLayoutTableLayout_Auto;
        tableStyle.groups[PrLayoutGroup_Table] = prLayoutTableStyleIntern(tree, &tracks);
        const auto table = prLayoutTreeFrameElement(tree, parent, 0, prLayoutStyleIntern(tree, &tableStyle));

        auto rowStyle = prLayoutStyleDefault();
        box = prLayoutBoxStyleDefault();
        box.display = PrLayoutDisplay_TableRow;
        rowStyle.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        const auto rowIndex = prLayoutStyleIntern(tree, &rowStyle);
        const auto count = rows.front().size();
        const float x = look.transcriptStyle.captionPaddingX * k(), y = look.transcriptStyle.captionPaddingY * k();
        const auto rule = prLayoutUnitFromPx(look.ui.output_border_width * k());
        const auto edge = prColor16FromColor(rgb(look.prompt.border));
        if (sizing) {
            // Two rows of no height, unseen: each column's widest cell, then its longest word, in their cells' looks and
            // with their side rules and padding, so that the columns take the widths the whole table gives them.
            for (int which = 0; which < 2; ++which) {
                const auto row = prLayoutTreeFrameElement(tree, table, 0, rowIndex);
                tableSizers.push_back(row);
                for (size_t c = 0; c < count; ++c) {
                    auto cellStyle = prLayoutStyleDefault();
                    auto cellBox = prLayoutBoxStyleDefault();
                    cellBox.display = PrLayoutDisplay_TableCell;
                    padding(cellBox, 0, x, 0, x);
                    auto decoration = prLayoutDecorationStyleDefault();
                    for (const int side : {int(PrRectSide_Left), int(PrRectSide_Right)}) {
                        if (side == PrRectSide_Left && c != 0) continue;
                        cellBox.border[side] = rule;
                        decoration.borderColor[side] = edge;
                        decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
                    }
                    cellStyle.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &cellBox);
                    cellStyle.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
                    const auto cell = prLayoutTreeFrameElement(tree, row, 0, prLayoutStyleIntern(tree, &cellStyle));
                    auto body = textStyle(PrKitTextRole_Body, kChatTone);
                    body.wrap = PrKitWrap_Wrap;
                    const auto text = prKitText(kit, cell, {}, body);
                    // No height, its overflow hidden and unseen: it sizes the column alone.
                    auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, text));
                    auto clipBox = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
                    clipBox.height = px(0);
                    clipBox.overflowX = clipBox.overflowY = PrLayoutOverflow_Hidden;
                    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &clipBox);
                    prLayoutTreeFrameSetStyle(tree, text, prLayoutStyleIntern(tree, &record));
                    unseen(text);
                    if (wholeWords[c]) breakOnlyLongWords(text);
                    const auto span = [&](std::string_view words, PrKitTextRole role) {
                        auto look = textStyle(role, kChatTone);
                        look.wrap = PrKitWrap_Wrap;
                        const auto node = prKitText(kit, text, {}, look);
                        unseen(node);
                        if (wholeWords[c]) breakOnlyLongWords(node);
                        prLayoutTreeFrameText(tree, node, 0, sv(words));
                    };
                    if (which == 0) {
                        const auto r = sizing->widest[c];
                        if (c < rows[r].size())
                            for (const auto& run : rows[r][c].runs) span(run.text, tableRole(r, run.role));
                    } else if (!sizing->longest[c].text.empty()) {
                        span(sizing->longest[c].text, sizing->longest[c].role);
                    }
                }
            }
        }
        for (size_t r = rowFrom; r < rowTo; ++r) {
            const auto row = prLayoutTreeFrameElement(tree, table, 0, rowIndex);
            for (size_t c = 0; c < count; ++c) {
                auto cellStyle = prLayoutStyleDefault();
                auto cellBox = prLayoutBoxStyleDefault();
                cellBox.display = PrLayoutDisplay_TableCell;
                padding(cellBox, y, x, y, x);
                auto decoration = prLayoutDecorationStyleDefault();
                if (r == 0) decoration.background = prColor16FromColor(rgb(look.transcriptStyle.codeFill));
                for (int side = 0; side < PrRectSide_Count; ++side) {
                    if ((side == PrRectSide_Top && r != 0) || (side == PrRectSide_Left && c != 0)) continue;
                    cellBox.border[side] = rule;
                    decoration.borderColor[side] = edge;
                    decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
                }
                // The table's outer corners are round (ui_style table_corner_radius), as the bubble round it is: each
                // corner cell rounds its own outer corner, its rules and its fill with it.
                const float corner = look.ui.table_corner_radius * k();
                const bool top = r == 0, bottom = r + 1 == rows.size(), first = c == 0, last = c + 1 == count;
                for (const auto [at, round] : {std::pair{0, top && first}, std::pair{1, top && last},
                        std::pair{2, bottom && last}, std::pair{3, bottom && first}})
                    if (round) decoration.radii[2 * at] = decoration.radii[2 * at + 1] = px(corner);
                cellStyle.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &cellBox);
                cellStyle.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
                const auto cell = prLayoutTreeFrameElement(tree, row, 0, prLayoutStyleIntern(tree, &cellStyle));
                if (c >= rows[r].size()) continue;
                const auto& source = rows[r][c];
                auto body = textStyle(PrKitTextRole_Body, kChatTone);
                body.align = source.align;
                body.wrap = PrKitWrap_Wrap;
                const auto text = prKitText(kit, cell, {}, body);
                if (wholeWords[c]) breakOnlyLongWords(text);
                // A double-click in a cell quotes only that cell (Glenn, 2026-11-30: "When I click on text in a cell of a
                // table, I want just that cell.").
                std::string cellText;
                for (const auto& run : source.runs) cellText += run.text;
                view.selection.quoteAs(text, std::move(cellText));
                for (std::size_t n = 0; n < source.runs.size(); ++n) {
                    const auto& run = source.runs[n];
                    // The header row is drawn heavier, each run keeping its own look: body text strong, code strong mono.
                    const auto role = r != 0 ? run.role : run.role == PrKitTextRole_Body ? PrKitTextRole_Strong :
                        run.role == PrKitTextRole_Mono ? PrKitTextRole_MonoStrong : run.role;
                    auto style = textStyle(static_cast<PrKitTextRole>(role), kChatTone);
                    style.wrap = PrKitWrap_Wrap;
                    const auto span = prKitText(kit, text, {}, style);
                    if (wholeWords[c]) breakOnlyLongWords(span);
                    ink(span, source.highlight ? look.colors.table_highlight_ink : run.href.empty() ?
                        look.transcriptStyle.ink : look.transcriptStyle.linkInk.value_or(look.tabs.selectedFill), true);
                    // A highlighted cell (`==...==`, ChatCell::highlight): its words on a rounded chip in the working
                    // blue (the busy cursor's bright end, ui_style cursor_busy_bright_*), padded at its two ends.
                    if (source.highlight) {
                        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, span));
                        auto chip = prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
                        chip.background = prColor16FromColor(cursorFill(look, CursorState::Busy, kBreathLevels - 1));
                        radius(chip, look.ui.table_highlight_radius * k());
                        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &chip);
                        auto chipBox = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
                        const float pad = look.ui.table_highlight_padding * k();
                        if (n == 0) chipBox.padding[PrRectSide_Left] = px(pad);
                        if (n + 1 == source.runs.size()) chipBox.padding[PrRectSide_Right] = px(pad);
                        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &chipBox);
                        prLayoutTreeFrameSetStyle(tree, span, prLayoutStyleIntern(tree, &record));
                    }
                    const auto leaf = prLayoutTreeFrameText(tree, span, 0, sv(run.text));
                    if (!run.href.empty()) view.selection.link(leaf, run.href);
                }
            }
        }
        return table;
    }

    // ---- Reading: the find bar (docs/ui-configuration.md) ----

    // An entry the transcript leaves out (a hidden tool or notice): the items skip it and the find bar finds nothing in
    // it.
    bool hiddenEntry(const Entry& e) const { return hiddenEntry(e, view.hideMode); }
    // In hide mode (`hide`), also AI-to-AI talk, chatter and the AI's command-line activity (hideModeKeeps).
    bool hiddenEntry(const Entry& e, bool hide) const {
        // An account switch shows in its blue bubble in hide mode too, whatever the profile hides (Glenn, 2026-11-30:
        // "If you auto switch to another account, show it to me").
        if (!switchLine(e).empty()) return false;
        return !hideModeKeeps(look.transcriptStyle, e, hide) || (e.kind == EntryKind::Tool && (!look.transcriptStyle.showTools ||
                    look.transcriptStyle.hidesTool(e.text))) ||
               (e.kind == EntryKind::Notice && !look.transcriptStyle.showsNotice(e.text));
    }

    // The line above a bus message's body, as the window shows it (ui_text bus_label: "message from <sender>").
    std::string busLabel(std::string_view sender) const {
        return uiFormat(look.words.bus_label, {{"sender", sender}});
    }
    static std::string copySource(const Entry& e) {
        return e.kind == EntryKind::Bus ? std::string(busLine(e.text).body) : e.text;
    }
    void copyText(const std::string& text) { copyFrom(view, text); }

    // The texts the find bar searches in the entry at a place, as the view sets them (TranscriptFind::Units).
    std::vector<std::string> findUnits(const Tab& tab, std::size_t i) {
        std::vector<std::string> units;
        const Entry& e = tab.transcript[i];
        if (hiddenEntry(e)) return units;
        std::string_view source = e.text;
        if (e.kind == EntryKind::Bus) {
            const auto line = busLine(e.text);
            if (!line.sender.empty()) units.emplace_back(busLabel(line.sender));
            source = line.body;
        }
        if (e.kind == EntryKind::Tool || !look.transcriptStyle.markdown) {
            units.emplace_back(source);
            return units;
        }
        // Parsed here, not through the view's cache of the messages it draws (View::markdown): a count over thousands of
        // entries would push every message in sight out of it, and the next round would parse them all again.
        for (const auto& paragraph : parseChatMarkdown(source, e.kind != EntryKind::AI)) {
            if (!paragraph.marker.empty()) units.push_back(paragraph.marker);
            for (const auto& row : paragraph.tableRows)
                for (const auto& cell : row)
                    for (const auto& run : cell.runs) units.push_back(run.text);
            for (const auto& run : paragraph.runs) {
                std::string_view text = run.text;
                if (run.decoration && text.starts_with("│ ")) text.remove_prefix(std::string_view("│ ").size());
                if (!text.empty()) units.emplace_back(text);
            }
        }
        return units;
    }

    // The find bar's matches in a piece of a long entry (EntryPiece), counted in the texts the piece sets, in order, as
    // lightMatches counts them in its nodes.
    std::uint32_t pieceMatches(const ChatMarkdown& paragraphs, const EntryPiece& piece, std::string_view query) {
        std::uint32_t n = 0;
        const auto count = [&](std::string_view text) { n += std::uint32_t(TranscriptFind::find(text, query).size()); };
        const std::size_t end = std::min<std::size_t>(paragraphs.size(), piece.to.at > 0 ? std::size_t(piece.to.paragraph) + 1 :
            std::size_t(piece.to.paragraph));
        for (std::size_t i = piece.from.paragraph; i < end; ++i) {
            const auto& paragraph = paragraphs[i];
            if (!paragraph.image.empty()) continue;
            const std::size_t from = i == piece.from.paragraph ? piece.from.at : 0;
            const std::size_t to = i == piece.to.paragraph && piece.to.at > 0 ? piece.to.at : SIZE_MAX;
            if (!paragraph.tableRows.empty()) {
                for (std::size_t r = from; r < std::min(to, paragraph.tableRows.size()); ++r)
                    for (const auto& cell : paragraph.tableRows[r])
                        for (const auto& run : cell.runs) count(run.text);
                continue;
            }
            if (paragraph.depth && from == 0) count(paragraph.marker);
            std::size_t at = 0;
            for (const auto& run : paragraph.runs) {
                std::string_view content = run.text;
                if (&run == &paragraph.runs.front() && quotedParagraph(paragraph)) content.remove_prefix(std::string_view("│ ").size());
                const std::size_t start = at;
                at += content.size();
                const std::size_t a = std::max(start, from), b = std::min(at, to);
                if (a < b) count(content.substr(a - start, b - a));
            }
        }
        return n;
    }
    // The find bar's matches in an entry's pieces before item `item` (one of its pieces).
    std::uint32_t matchesBefore(const Tab& tab, const TranscriptItems& items, std::size_t item) {
        if (items.pieces[item].index == 0) return 0;
        const auto& paragraphs = view.markdown.get(tab.transcript[items.first[item]].text, false);
        std::uint32_t n = 0;
        for (std::size_t i = item - items.pieces[item].index; i < item; ++i)
            n += pieceMatches(paragraphs, items.pieces[i], view.find.matches.query());
        return n;
    }

    // Lights the find bar's matches in the items declared this round, the current one brighter, and brings the current
    // one into view when asked. A collapsed bus message holding the current match was declared expanded.
    void lightMatches(const Tab& tab, const TranscriptItems& items) {
        auto& bar = view.find;
        if (!bar.open || bar.tab != tab.id || bar.matches.query().empty()) return;
        const auto* current = bar.matches.current();
        std::vector<PrLayoutNode> controls;
        for (const auto& c : view.controls) controls.push_back(c.node);
        controls.insert(controls.end(), tableSizers.begin(), tableSizers.end());
        const auto match = prColor16FromColor(rgb(look.colors.find_match));
        const auto now = prColor16FromColor(rgb(look.colors.find_current));
        PrLayoutNode reveal = kPrLayoutNodeNone;
        for (const auto& [item, node] : items.declared) {
            if (item >= items.first.size()) continue;
            const std::size_t entry = items.first[item];
            if (!bar.matches.matchesIn(entry) && items.count[item] == 1) continue;
            std::uint32_t ordinal = matchesBefore(tab, items, item);    // a long entry's matches in its pieces above
            std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
                if (std::find(controls.begin(), controls.end(), n) != controls.end()) return;
                if (prLayoutNodeKind(tree, n) == PrLayoutNodeKind_Text) {
                    const auto text = prLayoutNodeText(tree, n);
                    const auto at = TranscriptFind::find({text.data, text.size}, bar.matches.query());
                    if (at.empty()) return;
                    std::vector<PrLayoutHighlight> lights;
                    for (const auto offset : at) {
                        PrLayoutHighlight h{};
                        h.start = static_cast<uint32_t>(offset);
                        h.end = static_cast<uint32_t>(offset + bar.matches.query().size());
                        const bool isCurrent = current && current->entry == entry && current->ordinal == ordinal;
                        h.background = isCurrent ? now : match;
                        if (isCurrent) reveal = n;
                        lights.push_back(h);
                        ++ordinal;
                    }
                    prLayoutTreeFrameSetHighlights(tree, n, lights.data(), static_cast<uint32_t>(lights.size()));
                    return;
                }
                for (auto c = prLayoutNodeFirstChild(tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree, c))
                    walk(c);
            };
            walk(node);
        }
        if (bar.reveal && reveal != kPrLayoutNodeNone) {
            prUiReveal(ui, reveal, PrUiScrollBehavior_Instant);
            bar.reveal = false;
        }
    }

    // The find bar: its field, how many matches and which, and the buttons to the previous and next.
    void findBar(PrLayoutNode window) {
        auto& bar = view.find;
        if (!bar.open || !model.tab_count()) return;
        const auto& tab = model.tab(model.active());
        PrKitBoxStyle layout{.direction = PrKitDirection_Row, .align = PrKitAlign_Center, .gap = 8 * k()};
        layout.padding.top = layout.padding.bottom = 6 * k();
        layout.padding.left = layout.padding.right = look.ui.column_inset * k();
        const auto row = prKitBox(kit, window, {.key = prHashString(sv("find-bar"), tab.id)}, layout);
        PrKitTextField field{};
        field.key = prHashString(sv("find-field"), tab.id);
        const auto& query = bar.matches.query();
        field.text = sv(query);
        const auto edit = prKitTextField(kit, row, field, PrKitFieldStyle{});
        view.textFields.push_back(edit);
        prKitPlace(kit, edit, {.width = prKitPercent(40), .flex = PrKitFlex_Fixed});
        bar.field = edit;
        if (bar.focus) {
            prUiSetFocus(ui, edit);
            prUiTextEditSetSelection(ui, edit, PrUiTextSelection{0, static_cast<uint32_t>(query.size())});
            bar.focus = false;
        }
        PrStringView changed{};
        if (prKitTextChanged(kit, edit, &changed)) {
            bar.matches.setQuery(std::string_view(changed.data, changed.size));
            refreshFind(tab, true);
            bar.reveal = true;
        }
        const auto& words = look.words;
        std::string count;
        if (!query.empty()) {
            if (!bar.matches.count()) {
                count = words.find_none;
            } else {
                const auto current = std::to_string(*bar.matches.position() + 1);
                const auto total = std::to_string(bar.matches.count()) + (bar.matches.capped() ? "+" : "");
                const bool loading = view.historyLoading && view.historyLoading(tab.id);
                count = uiFormat(loading ? words.find_count_loading : words.find_count,
                    {{"current", current}, {"total", total}});
            }
        }
        label(row, count, textStyle(PrKitTextRole_BodySmall, kStatusTone));
        const auto previous = prKitButton(kit, row, {.key = prHashString(sv("find-previous"), tab.id),
            .text = sv(words.find_previous)}, {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
        const auto next = prKitButton(kit, row, {.key = prHashString(sv("find-next"), tab.id),
            .text = sv(words.find_next)}, {.variant = PrKitButtonVariant_Ghost, .size = PrKitControlSize_Sm});
        if (prKitActivated(kit, previous)) { bar.matches.previous(); bar.reveal = true; }
        if (prKitActivated(kit, next)) { bar.matches.next(); bar.reveal = true; }
    }

    // Counts the find bar's matches over the tab's transcript (TranscriptFind::refresh), making the units of
    // kFindUnitBytes of entries a frame, so that opening the bar, or a key, over a long transcript never holds a frame;
    // frames follow while some are left. A window that counts no frames makes them all at once.
    void refreshFind(const Tab& tab, bool force) {
        std::size_t budget = SIZE_MAX;
        if (view.frameSerial != 0) {
            budget = view.findUnitsFrame != view.frameSerial ? kFindUnitBytes : 0;
            view.findUnitsFrame = view.frameSerial;
        }
        view.find.matches.refresh(tab.transcript, tab.transcriptGeneration, [&](std::size_t i) { return findUnits(tab, i); },
            force, budget);
        view.energyAnimating |= view.find.matches.pending();
    }

    void openFind() {
        if (!model.tab_count() || model.tab(model.active()).kind != TabKind::AI) return;
        auto& bar = view.find;
        bar.open = true;
        bar.focus = true;
        if (bar.tab != model.tab(model.active()).id) bar.matches.forget();
        bar.tab = model.tab(model.active()).id;
        bar.matches.refresh({}, ~std::uint64_t(0), {}, true);
        bar.reveal = true;
        view.selection.clear();
        view.promptDismissed = false;
    }

    void closeFind() {
        view.find.open = false;
        view.find.field = kPrLayoutNodeNone;
        if (view.prompt) prUiSetFocus(ui, view.prompt);
    }


    // Advance of `text` in `font`, with no wrap. menuTextWidth is unchanged; this is the reply measure.
    float shapedAdvance(std::string_view text, PrTextFont* font) {
        if (text.empty()) return 0;
        const float fallback = float(text.size()) * kit->theme.types[PrKitTextRole_Body].size * 0.6f;
        if (!view.windowShaper && !fallbackTabShaper)
            fallbackTabShaper.reset(prTextShaperCreate(PrTextShaperBackend_Default));
        auto* shaper = view.windowShaper ? view.windowShaper : fallbackTabShaper.get();
        if (!shaper || !font) return fallback;
        if (!tabLayout) tabLayout.reset(prTextLayoutCreate());
        const PrTextLayoutDesc desc{.text = sv(text), .font = font, .shaper = shaper};
        prTextLayoutSet(tabLayout.get(), &desc);
        ++view.typesetLayouts;
        return prTextLayoutExtent(tabLayout.get()).x;
    }

    // The advance of a piece of a line in `font`. A layout's extent leaves out the white space that ends its text, which
    // is right for the line's last piece, but a piece the line goes on past (the words before an inline code chip) takes
    // that space on the line: then its width is measured with a letter after it, less the letter.
    float pieceAdvance(std::string_view text, PrTextFont* font, bool lineGoesOn) {
        if (!lineGoesOn || text.empty() || (text.back() != ' ' && text.back() != '\t')) return shapedAdvance(text, font);
        std::string held(text);
        held += 'x';
        return shapedAdvance(held, font) - shapedAdvance("x", font);
    }

    // A stretch of a paragraph's drawn text, [begin, end), in the face it is drawn in.
    // `inset` is the width the piece's box adds around its text: an inline code chip's padding on both sides, which the
    // layout counts on the line and the advance of its text alone does not.
    struct OrphanPiece {
        std::size_t begin;
        std::size_t end;
        PrTextFont* font;
        float inset = 0;
    };

    // A piece of a paragraph shaped once, on one line, with a letter after it (orphanCaretSpan).
    struct OrphanCarets {
        std::unique_ptr<PrTextLayout, decltype(&prTextLayoutDestroy)> layout{nullptr, prTextLayoutDestroy};
        std::string text;
        bool made = false;
    };

    // The advance of bytes [from, to) of a piece's `text` in `font`: the distance between the carets at those bytes of
    // the piece shaped once on one line (`carets`, made at the first ask), as the layout sets the words of a line in one
    // shaping. The piece is shaped with a letter after it, so the caret at its end is that letter's left edge and a
    // stretch that ends in white space keeps it, as pieceAdvance measures it. None when the piece cannot be shaped, an
    // end is inside a character, or the carets run right to left: then the caller shapes the stretch alone.
    std::optional<float> orphanCaretSpan(OrphanCarets& carets, std::string_view text, PrTextFont* font,
                                         std::size_t from, std::size_t to) {
        if (!carets.made) {
            carets.made = true;
            if (!view.windowShaper && !fallbackTabShaper)
                fallbackTabShaper.reset(prTextShaperCreate(PrTextShaperBackend_Default));
            auto* shaper = view.windowShaper ? view.windowShaper : fallbackTabShaper.get();
            if (shaper && font && !text.empty()) {
                carets.text.assign(text);
                carets.text += 'x';
                carets.layout.reset(prTextLayoutCreate());
                const PrTextLayoutDesc desc{.text = sv(carets.text), .font = font, .shaper = shaper};
                prTextLayoutSet(carets.layout.get(), &desc);
                ++view.typesetLayouts;
                if (prTextLayoutLineCount(carets.layout.get()) != 1) carets.layout.reset();
            }
        }
        if (!carets.layout || from > to || to >= carets.text.size()) return std::nullopt;
        const auto inside = [&](std::size_t at) { return (static_cast<unsigned char>(carets.text[at]) & 0xC0) == 0x80; };
        if (inside(from) || inside(to)) return std::nullopt;
        const float left = prTextLayoutCaret(carets.layout.get(), uint32_t(from)).x;
        const float right = prTextLayoutCaret(carets.layout.get(), uint32_t(to)).x;
        if (!(right >= left)) return std::nullopt;
        return right - left;
    }

    // The byte to break `drawn` at so its last line is not one short word alone (replyOrphanBreak), wrapped at `width`
    // with each piece in its own face; npos keeps the greedy wrap. Kept by the text, its faces and the width
    // (View::orphanBreaks, emptied past 512 as toolLinks is): the shaping runs once for a paragraph at a width, and a
    // round that draws it again only looks it up (Rowan's review, 2026-12-02: "no flicker, ever", nothing per round).
    std::size_t orphanBreak(std::string_view drawn, const std::vector<OrphanPiece>& pieces, float width) {
        if (!(width >= 1) || drawn.empty() || pieces.empty()) return std::string_view::npos;
        std::string key;
        key.reserve(drawn.size() + sizeof width + pieces.size() * (2 * sizeof(std::size_t) + sizeof(void*) + 8));
        const auto put = [&](const auto& value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); };
        put(width);
        put(pieces.size());
        for (const auto& piece : pieces) {
            put(piece.begin);
            put(piece.end);
            put(piece.font);
            put(piece.inset);
            if (piece.font) {
                const auto face = prTextFontStyle(piece.font);
                put(face.size);
                put(face.weight);
            }
        }
        key.append(drawn);
        if (const auto found = view.orphanBreaks.find(key); found != view.orphanBreaks.end()) return found->second;
        // Each piece is shaped once and a stretch of it measures as the distance between the carets at its ends
        // (orphanCaretSpan): the greedy count asks for the advance of each line's first words again and again, and
        // shaping every such slice afresh made the replies in sight cost a window's first frame 3 to 5 ms on the studio
        // and over 10 ms on x86 Linux, where the first frame keeps 4 ms (docs/frame-budget.md).
        std::vector<OrphanCarets> carets(pieces.size());
        const std::size_t at = replyOrphanBreak(drawn, width, [&](std::string_view slice) {
            const char* base = drawn.data();
            if (slice.data() < base || slice.data() + slice.size() > base + drawn.size())
                return shapedAdvance(slice, pieces.front().font);
            const std::size_t from = std::size_t(slice.data() - base);
            const std::size_t to = from + slice.size();
            float advance = 0;
            for (std::size_t p = 0; p < pieces.size(); ++p) {
                const auto& piece = pieces[p];
                if (piece.end <= from || piece.begin >= to) continue;
                const std::size_t a = std::max(piece.begin, from);
                const std::size_t b = std::min(piece.end, to);
                const auto span = orphanCaretSpan(carets[p], drawn.substr(piece.begin, piece.end - piece.begin), piece.font,
                                                  a - piece.begin, b - piece.begin);
                advance += (span ? *span : pieceAdvance(std::string_view(base + a, b - a), piece.font, b < to)) + piece.inset;
            }
            return advance;
        });
        if (view.orphanBreaks.size() >= 4096) view.orphanBreaks.clear();
        view.orphanBreaks.emplace(std::move(key), at);
        return at;
    }

    PrTextFont* replyRunFont(PrKitTextRole role, bool inlineCode, bool emphasized) {
        PrTextFont* font = kit->fonts[role];
        if (!font) return nullptr;
        if (inlineCode) {
            auto face = prTextFontStyle(font);
            face.size += look.transcriptStyle.codeSizeOffset * k();
            if (!view.inlineFont || prTextFontStyle(view.inlineFont.get()).size != face.size ||
                    prTextFontSet(view.inlineFont.get()) != kit->theme.fonts) {
                const PrTextFontDesc desc{.set = kit->theme.fonts, .families = &kit->theme.mono,
                    .familyCount = 1, .style = face, .locale = prTextFontLocale(font)};
                view.inlineFont.reset(prTextFontCreate(&desc));
            }
            return view.inlineFont.get();
        }
        if (emphasized)
            return madeFace(font, &kit->theme.ui, kit->theme.types[PrKitTextRole_Strong].weight, true);
        return font;
    }

    void makeInline(PrLayoutNode node) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        record.groups[PrLayoutGroup_Box] = prLayoutStyleDefault().groups[PrLayoutGroup_Box];
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    void forceLineBreak(PrLayoutNode paragraph) {
        auto breakStyle = prLayoutStyleDefault();
        prLayoutTreeFrameLineBreak(tree, paragraph, 0, prLayoutStyleIntern(tree, &breakStyle));
    }

    // `text` in two inline halves. Byte `at` starts the second, so the space before it stays on the first.
    PrLayoutNode brokenPlain(PrLayoutNode parent, std::string_view text, PrKitTextStyle appearance, std::size_t at) {
        auto wrapping = appearance;
        wrapping.wrap = PrKitWrap_Wrap;
        const auto node = prKitText(kit, parent, {}, wrapping);
        auto piece = [&](std::string_view part) {
            if (part.empty()) return;
            const auto span = prKitText(kit, node, {}, wrapping);
            makeInline(span);
            prLayoutTreeFrameText(tree, span, 0, sv(part));
        };
        piece(text.substr(0, at));
        forceLineBreak(node);
        piece(text.substr(at));
        return node;
    }

    // The band above an AI reply's first line. A line box keeps half of (line height - ascent - descent)
    // above the face's content area, floored to a target pixel, which is where layoutTextExtent puts that area.
    float firstLineClearance(PrKitTextRole role, float lineHeightPx) const {
        float ratio = prLayoutTreeTargetPixelRatio(tree);
        if (!(ratio > 0.f)) ratio = 1.f;
        PrTextFont* font = kit->fonts[role];
        const float size = font ? prTextFontStyle(font).size : kit->theme.types[role].size;
        float ascentPx = size * 0.8f;
        float descentPx = size * 0.2f;
        if (font) {
            const uint32_t first = prTextFontFirst(font);
            if (first != kPrTextMatchNone) {
                const PrFontMetrics metrics = prFontMetrics(prTextFontMatchedFont(font, first));
                ascentPx = metrics.ascent * size;
                descentPx = metrics.descent * size;
            }
        }
        auto roundToTarget = [&](float px) {
            const double snapped = std::round(double(px) * double(ratio)) / double(ratio);
            return prLayoutUnitFromPxFloorDouble(snapped);
        };
        const PrLayoutUnit content = roundToTarget(ascentPx) + roundToTarget(descentPx);
        const PrLayoutUnit height = prLayoutUnitFromPx(lineHeightPx);
        if (height.raw <= content.raw) return 0.f;
        PrLayoutUnit half{(height.raw - content.raw) / 2};
        const float units = float(kPrLayoutUnitsPerPx) / ratio;
        const int32_t step = units == std::floor(units) && units >= 1.f ? int32_t(units) : 0;
        if (step != 0) {
            int32_t below = half.raw % step;
            if (below < 0) below += step;
            half.raw -= below;
        } else {
            const double px = prLayoutUnitToPxDouble(half);
            half = prLayoutUnitFromPxFloorDouble(std::floor(px * double(ratio)) / double(ratio));
        }
        return half.raw > 0 ? prLayoutUnitToPx(half) : 0.f;
    }

    // Takes the first line's half-leading back, so the line's text sits on the bubble's content top.
    void seatFirstLine(PrLayoutNode block, float band) {
        if (!(band > 0.f)) return;
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, block));
        auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
        box.margin[PrRectSide_Top] = px(-band);
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        prLayoutTreeFrameSetStyle(tree, block, prLayoutStyleIntern(tree, &record));
    }

    // The first line of an AI reply. A quote's line pitch replaces the body strut; any other first line is the taller
    // of its own face and the body strut the paragraph is set on.
    void seatReply(PrLayoutNode block, const ChatMarkdown& paragraphs) {
        if (paragraphs.empty() || !paragraphs.front().image.empty() || !paragraphs.front().tableRows.empty()) return;
        const auto& runs = paragraphs.front().runs;
        if (runs.empty()) return;
        // The bar as raw UTF-8, as chat_markdown.cpp writes it: a universal-character-name in a narrow literal is
        // mapped through the code page by MSVC (C4566 at /W4 /WX, 1252 has no bar).
        const bool quoted = runs.front().text.starts_with("│ ");
        PrKitTextRole role = PrKitTextRole_Body;
        for (const auto& run : runs) {
            if (run.decoration || run.text.empty()) continue;
            role = run.role;
            break;
        }
        const auto& bodyType = kit->theme.types[PrKitTextRole_Body];
        const float lineHeight = quoted ? bodyType.size * look.ui.quote_line_pitch : kit->theme.types[role].lineHeight;
        float band = firstLineClearance(quoted ? PrKitTextRole_Body : role, lineHeight);
        if (!quoted) {
            const float strut = firstLineClearance(PrKitTextRole_Body, bodyType.lineHeight);
            if (strut > band) band = strut;
        }
        seatFirstLine(block, band);
    }

    // The /info answer as a card (Glenn, 2026-12-03: "The /info page feels poorly laid out"): each section's title in
    // the strong face with a small gap under it, then its rows as a borderless two-column table, every label in one
    // column in the muted ink and every value at the same left edge in the notice's ink, rows evenly and tightly spaced;
    // a section of values alone (the working directories) is a column of them. Code (the model, a path) is drawn in
    // the monospace face with no chip; plain words in the body face. The card is as wide as its content.
    void sessionInfo(PrLayoutNode parent, const std::vector<ChatInfoSection>& sections, PrKitTone tone) {
        const auto& style = look.transcriptStyle;
        const float pitch = look.ui.line_pitch * k();
        const float em = kit->theme.types[PrKitTextRole_Body].size;
        const auto selection = prColor16FromColor(faded(rgb(look.prompt.selection), look.ui.transcript_selection_opacity));
        const auto muted = prColor16FromColor(faded(rgb(style.noticeInk), look.ui.prompt_markup_opacity));
        const float rowGap = style.listItemGapLines * pitch;
        view.sessionInfoLabels.clear();
        view.sessionInfoValues.clear();
        const auto card = prKitBox(kit, parent, {}, {.align = PrKitAlign_Start});
        const auto margin = [&](PrLayoutNode node, float top) {
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
            auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            box.margin[PrRectSide_Top] = px(top);
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
        };
        // A value: its Markdown inline text, code in the monospace face, a link in the link ink.
        const auto value = [&](PrLayoutNode cell, const std::string& source) {
            auto body = textStyle(PrKitTextRole_Body, tone);
            body.wrap = PrKitWrap_Wrap;
            const auto text = prKitText(kit, cell, {}, body);
            for (const auto& paragraph : parseChatMarkdown(source, true)) {
                for (const auto& run : paragraph.runs) {
                    if (run.text.empty()) continue;
                    // Cast: the roles are an unnamed enum, which MSVC warns of narrowing to PrKitTextRole (C4244).
                    const auto runRole = static_cast<PrKitTextRole>(run.inlineCode ? PrKitTextRole_Mono : PrKitTextRole_Body);
                    auto runStyle = textStyle(runRole, tone);
                    runStyle.wrap = PrKitWrap_Wrap;
                    const auto span = prKitText(kit, text, {}, runStyle);
                    ink(span, run.href.empty() ? style.noticeInk : style.linkInk.value_or(look.tabs.selectedFill), true);
                    if (run.inlineCode) inlineCodeLook(span, false);
                    const auto leaf = prLayoutTreeFrameText(tree, span, 0, sv(run.text));
                    if (!run.href.empty()) view.selection.link(leaf, run.href);
                }
            }
            view.selection.paragraph(text, selection);
            view.sessionInfoValues.push_back(text);
            return text;
        };
        for (size_t s = 0; s < sections.size(); ++s) {
            const auto& section = sections[s];
            const auto title = label(card, section.title, textStyle(PrKitTextRole_Strong, tone));
            ink(title, style.noticeInk);
            view.selection.paragraph(title, selection);
            // A section stands a line below the one above it, its rows close under its title.
            if (s) margin(title, pitch);
            const bool labelled = std::any_of(section.rows.begin(), section.rows.end(),
                [](const auto& row) { return !row.label.empty(); });
            if (!labelled) {
                for (size_t r = 0; r < section.rows.size(); ++r)
                    margin(value(card, section.rows[r].value), r ? rowGap : style.headingGapLines * pitch);
                continue;
            }
            auto tableStyle = prLayoutStyleDefault();
            auto box = prLayoutBoxStyleDefault();
            box.display = PrLayoutDisplay_Table;
            box.margin[PrRectSide_Top] = px(style.headingGapLines * pitch);
            tableStyle.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            auto flex = prLayoutFlexStyleDefault();
            flex.alignSelf = PrLayoutAlignment_Start;
            tableStyle.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(tree, &flex);
            auto tracks = prLayoutTableStyleDefault();
            tracks.tableLayout = PrLayoutTableLayout_Auto;
            tableStyle.groups[PrLayoutGroup_Table] = prLayoutTableStyleIntern(tree, &tracks);
            const auto table = prLayoutTreeFrameElement(tree, card, 0, prLayoutStyleIntern(tree, &tableStyle));
            auto rowStyle = prLayoutStyleDefault();
            box = prLayoutBoxStyleDefault();
            box.display = PrLayoutDisplay_TableRow;
            rowStyle.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            const auto rowIndex = prLayoutStyleIntern(tree, &rowStyle);
            for (size_t r = 0; r < section.rows.size(); ++r) {
                const auto row = prLayoutTreeFrameElement(tree, table, 0, rowIndex);
                const auto cell = [&](bool name) {
                    auto cellStyle = prLayoutStyleDefault();
                    auto cellBox = prLayoutBoxStyleDefault();
                    cellBox.display = PrLayoutDisplay_TableCell;
                    padding(cellBox, r ? rowGap : 0, name ? em : 0, 0, 0);
                    cellStyle.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &cellBox);
                    return prLayoutTreeFrameElement(tree, row, 0, prLayoutStyleIntern(tree, &cellStyle));
                };
                const auto name = label(cell(true), section.rows[r].label, textStyle(PrKitTextRole_Body, tone));
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, name));
                auto colors = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
                colors.color = muted;
                record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &colors);
                prLayoutTreeFrameSetStyle(tree, name, prLayoutStyleIntern(tree, &record));
                view.sessionInfoLabels.push_back(name);
                value(cell(false), section.rows[r].value);
            }
        }
    }

    // With `piece`, only that piece of a long entry (EntryPiece, piecesOf): its paragraphs, and of a paragraph cut
    // between pieces only its own lines or rows, each as the whole entry sets it.
    void message(PrLayoutNode parent, std::string_view source, EntryKind speaker, double gain = 1,
            const View::GlyphTrail* trail = nullptr, const Tab* tab = nullptr, size_t entryIndex = SIZE_MAX,
            const EntryPiece* entryPiece = nullptr) {
        const bool cost = (speaker == EntryKind::AI || speaker == EntryKind::Notice) && isCostReport(source);
        const bool usage = cost || (speaker == EntryKind::AI && answersUsage(model.tab(model.active()), entryIndex)) ||
            (speaker == EntryKind::Notice && (source.starts_with("**Usage**\n") || source.starts_with("**Subscription usage**")));
        if (usage) {
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, parent));
            auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            const float y = look.ui.bubble_padding_y * k(), x = look.ui.bubble_padding_x * k();
            padding(box, y, x, y, x);
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            const auto bubble = prLayoutStyleRecord(tree, style(ui, look, Part::Bubble));
            record.groups[PrLayoutGroup_Decoration] = bubble.groups[PrLayoutGroup_Decoration];
            prLayoutTreeFrameSetStyle(tree, parent, prLayoutStyleIntern(tree, &record));
        }
        const auto& style = look.transcriptStyle;
        const auto tone = speaker == EntryKind::Person ? kPersonTone : speaker == EntryKind::Notice ? kNoticeTone : kChatTone;
        std::optional<unsigned> sourceInk;
        if (speaker == EntryKind::Notice) {
            sourceInk = style.noticeInk;
        } else if (speaker == EntryKind::Bus) {
            sourceInk = style.busInk;
        } else if (speaker == EntryKind::Person) {
            const auto tagged = style.messageInks.find(source);
            if (tagged != style.messageInks.end()) sourceInk = tagged->second;
        }
        const bool bold = tone == kPersonTone && look.transcriptStyle.personBold;
        const auto body = textStyle(static_cast<PrKitTextRole>(bold ? PrKitTextRole_Strong : PrKitTextRole_Body), tone);
        const auto plainLabel = [&](PrLayoutNode node) {
            if (trail) textNodes(tree, node, [&](auto leaf) { glyphLight(leaf, 0, *trail, look.transcriptStyle.ink); });
            if (gain != 1 || sourceInk) ink(node, sourceInk.value_or(style.personInk), false, gain);
            return node;
        };
        // An AI's reply drawn as one plain label (no Markdown in it) wraps at the measure as its paragraphs do.
        const auto proseMeasure = [&](PrLayoutNode node) {
            if (speaker == EntryKind::AI) placeReplyMeasure(node, tab);
            return node;
        };
        // A forced break splits one label into two leaves. Light each from where it sits in the source.
        const auto lightBroken = [&](PrLayoutNode node) {
            if (trail) {
                size_t at = 0;
                textNodes(tree, node, [&](auto leaf) {
                    glyphLight(leaf, at, *trail, look.transcriptStyle.ink);
                    at += prLayoutNodeText(tree, leaf).size;
                });
            }
            if (gain != 1 || sourceInk) ink(node, sourceInk.value_or(style.personInk), false, gain);
            return node;
        };
        // The reply still streaming (the open entry, after the transcript) keeps the greedy wrap on its last paragraph:
        // a break there would move a word down and back up as each word arrives. The paragraph takes its break once,
        // when the next one starts or the reply closes.
        const bool growing = tab != nullptr && entryIndex == tab->transcript.size();
        const auto plainAiBreak = [&](std::string_view text) {
            if (speaker != EntryKind::AI || growing) return std::string_view::npos;
            const auto role = static_cast<PrKitTextRole>(bold ? PrKitTextRole_Strong : PrKitTextRole_Body);
            return orphanBreak(text, {OrphanPiece{0, text.size(), kit->fonts[role]}}, replyMeasureWidth(tab));
        };
        size_t part = 0;
        const auto select = [&](PrLayoutNode p) {
            std::optional<ChatSelection::Block> id;
            if (speaker == EntryKind::AI && entryIndex != SIZE_MAX) id = ChatSelection::Block{entryIndex, part++};
            view.selection.paragraph(p, prColor16FromColor(faded(rgb(look.prompt.selection), look.ui.transcript_selection_opacity)), id);
        };
        // An AI's reply with no Markdown in it is one label at the measure, broken before its last line's orphan, its
        // first line seated on the bubble's top.
        const auto plainReply = [&] {
            const auto at = plainAiBreak(source);
            const auto node = at != std::string_view::npos ?
                lightBroken(proseMeasure(brokenPlain(parent, source, body, at))) :
                plainLabel(proseMeasure(label(parent, source, body)));
            if (speaker == EntryKind::AI && !usage)
                seatFirstLine(node, firstLineClearance(PrKitTextRole_Body, kit->theme.types[PrKitTextRole_Body].lineHeight));
            select(node);
        };
        if (!look.transcriptStyle.markdown) {
            plainReply();
            return;
        }
        constexpr std::string_view usageTitle = "**Usage**\n";
        if (speaker == EntryKind::Notice && source.starts_with(usageTitle)) {
            // Size both columns to their contents so every balance ends at the same edge, keeping session/rate footers below.
            std::vector<std::pair<std::string_view, std::string_view>> rows;
            std::vector<std::string_view> footers;
            auto remaining = source.substr(usageTitle.size());
            constexpr std::string_view rateFooter = "Using API Rate";
            constexpr std::string_view oldFooter = "Credits available";
            bool hasZeroLeft = false;
            // The locked card (AGENTS.md "The usage card"; owner, 2026-12-08: "never change this again."): a server's
            // rows read "Usage x% used", or Claude's "Weekly x% used" and "Fable y% used", and the card is those rows
            // alone, with no title above them. A server from before the lock sends "% left" rows under the title.
            bool locked = false;
            while (!remaining.empty()) {
                const auto newline = remaining.find('\n');
                const auto line = remaining.substr(0, newline);
                const bool used = line.ends_with("% used");
                const bool isQuota = used || line.ends_with("% left") || line.ends_with(" unavailable");
                locked = locked || used;
                if (footers.empty() && isQuota) {
                    const auto suffix = line.ends_with("% left") || used ? line.size() - 6 : line.size();
                    const auto gap = line.substr(0, suffix).rfind(' ');
                    if (gap != line.npos) {
                        rows.emplace_back(line.substr(0, gap), line.substr(gap + 1));
                        if (line.ends_with(" 0% left")) hasZeroLeft = true;
                    } else {
                        rows.clear();
                        break;
                    }
                } else if (!rows.empty() && !line.empty()) {
                    if (line == oldFooter) {
                        if (hasZeroLeft) footers.push_back(rateFooter);
                    } else {
                        footers.push_back(line);
                    }
                } else {
                    rows.clear();
                    break;
                }
                if (newline == remaining.npos) break;
                remaining.remove_prefix(newline + 1);
            }
            if (!rows.empty()) {
                if (!locked) select(plainLabel(label(parent, "Usage", textStyle(PrKitTextRole_Strong, tone))));
                const auto grid = prKitBox(kit, parent, {}, {.direction = PrKitDirection_Row,
                    .gap = look.transcriptStyle.captionPaddingX * k()});
                const auto names = prKitBox(kit, grid, {}, {.align = PrKitAlign_Start});
                const auto balances = prKitBox(kit, grid, {}, {.align = PrKitAlign_End});
                for (const auto& [name, balance] : rows) {
                    plainLabel(label(names, name, body));
                    plainLabel(label(balances, balance, body));
                }
                for (const auto footer : footers)
                    select(plainLabel(label(parent, footer, body)));
                return;
            }
        }
        if (speaker == EntryKind::Notice && source.starts_with("**Session info**")) {
            const auto sections = chatSessionInfo(source);
            if (!sections.empty()) {
                sessionInfo(parent, sections, tone);
                return;
            }
        }
        const auto report = cost ? costReportBlocks(source) : ChatMarkdown{};
        const auto& parsed = cost ? report : view.markdown.get(source, usage || speaker != EntryKind::AI);
        // A person's text as the prompt showed it (transcript_style.person_headings): a heading's text at the body's
        // size and weight (Glenn, 2026-12-05: a stray `=` under a line drew his message as a title).
        const auto asPrompt = bubbleParagraphs(look.transcriptStyle, speaker, parsed);
        const auto& paragraphs = asPrompt ? *asPrompt : parsed;
        if (paragraphs.size() == 1 && paragraphs.front().runs.size() == 1 && paragraphs.front().runs.front().href.empty() && !paragraphs.front().depth &&
                paragraphs.front().runs.front().role == PrKitTextRole_Body && paragraphs.front().runs.front().text == source) {
            plainReply();
            return;
        }
        // Desktop tables share the reply column. Mobile (iOS, the build with no processes) keeps its edge-to-edge table
        // layout. Decided by `if constexpr`, so the desktop build has no condition that is always false (MSVC C4127).
        bool wideTables = false;
        if constexpr (!NEXUS_PROCESSES)
            wideTables = speaker == EntryKind::AI && std::any_of(paragraphs.begin(), paragraphs.end(),
                [](const auto& p) { return !p.tableRows.empty(); });
        if (wideTables) {
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, parent));
            auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            box.width = prLayoutLengthAuto();
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            auto flex = prLayoutFlexStyleRecord(tree, record.groups[PrLayoutGroup_Flex]);
            flex.alignSelf = PrLayoutAlignment_Stretch;
            record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(tree, &flex);
            prLayoutTreeFrameSetStyle(tree, parent, prLayoutStyleIntern(tree, &record));
        }
        const auto column = usage ? prKitBox(kit, parent, {}, {.gap = look.ui.bubble_padding_y * k()}) :
            element(parent, Part::Paragraphs);
        auto prose = wideTables ? kPrLayoutNodeNone : column;
        // The shared Markdown parser prefixes each quoted paragraph with this display marker.
        // If the source also contains literal bars, distinguish those from parser-inserted ones.
        constexpr std::string_view quoteMark = "│ ";
        const ChatMarkdown* classified = &paragraphs;
        if (source.find('>') != source.npos && source.find(quoteMark) != source.npos) {
            std::string literals(source);
            for (auto i = literals.find(quoteMark); i != literals.npos; i = literals.find(quoteMark, i + 1))
                literals.replace(i, quoteMark.size(), "┃ ");
            const auto& marked = view.markdown.get(literals, usage || speaker != EntryKind::AI);
            if (marked.size() == paragraphs.size()) classified = &marked;
        }
        PrLayoutNode quote = kPrLayoutNodeNone;
        PrLayoutNode list = kPrLayoutNodeNone;
        size_t sourceOffset = 0;
        std::size_t images = 0;
        const bool hasQuote = source.find('>') != source.npos;
        const auto isQuote = [&](size_t i) {
            if (!hasQuote || i >= classified->size()) return false;
            const auto& runs = (*classified)[i].runs;
            return !runs.empty() && runs.front().role == PrKitTextRole_Body && runs.front().text.starts_with(quoteMark);
        };
        const auto punctuation = [&](PrLayoutNode text, std::string_view mark) {
            const auto span = prKitText(kit, text, {}, textStyle(PrKitTextRole_Heading, tone));
            ink(span, style.linkInk.value_or(look.tabs.selectedFill), true, gain);
            prLayoutTreeFrameText(tree, span, 0, sv(mark));
            return span;
        };
        // A piece's paragraphs, and its first one's images and selection blocks as the whole entry counts them.
        size_t firstParagraph = 0, endParagraph = paragraphs.size();
        if (entryPiece) {
            firstParagraph = std::min<size_t>(entryPiece->from.paragraph, paragraphs.size());
            endParagraph = std::min<size_t>(paragraphs.size(), entryPiece->to.at > 0 ? size_t(entryPiece->to.paragraph) + 1 :
                size_t(entryPiece->to.paragraph));
            for (size_t i = 0; i < firstParagraph; ++i) {
                if (paragraphs[i].image.empty()) ++part;
                else if (speaker == EntryKind::AI && tab != nullptr) ++images;
            }
        }
        // A block's distance from the block above it in the prose column (chatGapAbove): the column puts a paragraph's
        // blank line (Part::Paragraphs, line_pitch) between every two; after a heading, and from a paragraph into the list
        // it leads into, the block takes back the part of that line past its own gap.
        // `block` is what the paragraph put in the column: none for a list's next item, in the list already there.
        const auto spaceAbove = [&](size_t i, PrLayoutNode block) {
            if (usage || i == firstParagraph || block == kPrLayoutNodeNone || isQuote(i) || isQuote(i - 1)) return;
            const auto gap = chatGapAbove(paragraphs, i);
            const float lines = gap == ChatGap::AfterHeading ? look.transcriptStyle.headingGapLines :
                gap == ChatGap::LeadIn ? look.transcriptStyle.leadGapLines : 1.f;
            if (lines >= 1) return;
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, block));
            auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            box.margin[PrRectSide_Top] = px(-(1 - lines) * look.ui.line_pitch * k());
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            prLayoutTreeFrameSetStyle(tree, block, prLayoutStyleIntern(tree, &record));
        };
        for (size_t i = firstParagraph; i < endParagraph; ++i) {
            const auto& paragraph = paragraphs[i];
            // The part of the paragraph the piece holds: bytes of its drawn runs, or rows of a table.
            const size_t sliceFrom = entryPiece && i == entryPiece->from.paragraph ? entryPiece->from.at : 0;
            size_t sliceTo = entryPiece && i == entryPiece->to.paragraph && entryPiece->to.at > 0 ? entryPiece->to.at : SIZE_MAX;
            const bool sliced = sliceFrom > 0 || sliceTo != SIZE_MAX;
            if (!paragraph.image.empty()) {
                list = quote = kPrLayoutNodeNone;
                if (wideTables) prose = kPrLayoutNodeNone;   // the paragraphs after an image follow it
                if (speaker == EntryKind::AI && tab != nullptr) {
                    replyImage(column, *tab, paragraph, images++);
                } else {
                    // Only an AI's own reply shows an image: anyone else's path stays words.
                    const auto shown = (paragraph.alt.empty() ? std::string() : paragraph.alt + " ") + "(" + paragraph.image + ")";
                    select(plainLabel(label(column, shown, body)));
                }
                continue;
            }
            if (wideTables && !paragraph.tableRows.empty()) {
                list = quote = prose = kPrLayoutNodeNone;
                select(markdownTable(column, paragraph, tab, sliceFrom, sliceTo));
                continue;
            }
            const bool proseStarts = !prose;
            if (!prose) prose = element(element(column, Part::AssistantMessage), Part::Paragraphs);
            PrLayoutNode block = kPrLayoutNodeNone;
            const bool quoted = isQuote(i);
            if (quoted != (quote != kPrLayoutNodeNone)) {
                list = kPrLayoutNodeNone;
                quote = kPrLayoutNodeNone;
                if (quoted) {
                    const auto bar = quoteBar(prose);
                    // One quote gap from what stands above it and below it, not a paragraph's (quoteGap).
                    std::size_t next = i + 1;
                    while (next < paragraphs.size() && isQuote(next)) ++next;
                    quoteMargins(bar, i > 0 && !proseStarts, next < paragraphs.size() &&
                        !(wideTables && (!paragraphs[next].image.empty() || !paragraphs[next].tableRows.empty())),
                        speaker == EntryKind::Person && !usage);
                    if (quoteStyle().marks) {
                        const auto mark = punctuation(bar, "“");
                        prKitPlace(kit, mark, {.flex = PrKitFlex_Fixed, .align = PrKitAlign_Start});
                    }
                    quote = prKitBox(kit, bar, {}, {
                        .gap = look.ui.line_pitch * k() * look.transcriptStyle.listItemGapLines,
                        .place = {.minWidth = prKitPx(0), .flex = PrKitFlex_Fill}});
                }
            }
            const auto container = quoted ? quote : prose;
            if (!paragraph.tableRows.empty()) {
                list = kPrLayoutNodeNone;
                if (auto table = markdownTable(container, paragraph, tab, sliceFrom, sliceTo)) {
                    select(table);
                    spaceAbove(i, table);
                }
                continue;
            }
            const auto em = kit->theme.types[PrKitTextRole_Body].size;
            auto row = container;
            if (paragraph.depth) {
                PrKitBoxStyle layout{.direction = PrKitDirection_Row, .align = PrKitAlign_Start};
                layout.padding.left = em * (look.ui.list_column_em * paragraph.ancestorColumns +
                    (paragraph.depth - 1) * look.transcriptStyle.listGap);
                if (list == kPrLayoutNodeNone)
                    block = list = prKitBox(kit, container, {}, {.gap = look.ui.line_pitch * k() * look.transcriptStyle.listItemGapLines});
                row = prKitBox(kit, list, {}, layout);
                const auto marker = plainLabel(label(row, paragraph.marker, body));
                PrKitPlace gutter{};
                gutter.width = prKitPx(em * (look.ui.list_column_em * paragraph.markerColumns + look.transcriptStyle.listGap));
                gutter.flex = PrKitFlex_Fixed;
                prKitPlace(kit, marker, gutter);
            } else {
                list = kPrLayoutNodeNone;
            }
            const auto text = prKitText(kit, row, {}, body);
            if (row == container) block = text;
            if (quoted) quoteLinePitch(text);
            const auto plain = sourceInk.value_or(tone == kPersonTone ? style.personInk : style.ink);
            // A code block cut between pieces ends this one at the line feed before the cut, which the next piece's
            // first line stands below.
            if (sliceTo != SIZE_MAX && paragraph.codeBlock) {
                size_t at = 0;
                for (const auto& run : paragraph.runs) {
                    if (sliceTo > at && sliceTo <= at + run.text.size()) {
                        if (run.text[sliceTo - at - 1] == '\n') --sliceTo;
                        break;
                    }
                    at += run.text.size();
                }
            }
            // A run's text as drawn, of the piece's part of the paragraph: `at` is where the run starts among the
            // paragraph's drawn runs, and moves past it.
            const auto clipped = [&](const ChatRun& run, size_t& at) {
                std::string_view content = run.text;
                if (quoted && &run == &paragraph.runs.front() && content.starts_with(quoteMark))
                    content.remove_prefix(quoteMark.size());
                const size_t start = at;
                at += content.size();
                if (!sliced) return content;
                const size_t a = std::max(start, sliceFrom), b = std::min(at, sliceTo);
                return a < b ? content.substr(a - start, b - a) : std::string_view{};
            };
            std::size_t orphanAt = std::string_view::npos;
            if (speaker == EntryKind::AI && !paragraph.codeBlock && !(growing && i + 1 == paragraphs.size()) &&
                    sliceTo == SIZE_MAX) {
                std::string drawn;
                std::vector<OrphanPiece> pieces;
                size_t at = 0;
                for (const auto& run : paragraph.runs) {
                    const std::string_view content = clipped(run, at);
                    if (content.empty()) continue;
                    const auto role = quoted ? quoteRole() :
                        bold && run.role == PrKitTextRole_Body ? PrKitTextRole_Strong : run.role;
                    const bool emphasized = !quoted && (run.emphasized || (bold && run.role == PrKitTextRole_BodyItalic));
                    const std::size_t begin = drawn.size();
                    drawn.append(content);
                    // A code chip's padding is on the line too (inlineCodeLook): left out, the count fits more on a line
                    // than the layout does, its lines run ahead of the drawn ones, and the break lands mid-line.
                    pieces.push_back(OrphanPiece{begin, drawn.size(),
                        replyRunFont(static_cast<PrKitTextRole>(role), run.inlineCode && !quoted, emphasized),
                        run.inlineCode && !quoted ? 2.f * look.transcriptStyle.codePadding * k() : 0.f});
                }
                // The text wraps at the measure (placeReplyMeasure below), so the break is found at that width.
                orphanAt = orphanBreak(drawn, pieces, replyMeasureWidth(tab, proseIndent(paragraph, quoted)));
            }
            std::size_t drawnAt = 0;
            size_t runAt = 0;
            bool codeLineStart = true;   // a code block's next run starts a line (codeLines); a piece is cut at a line feed
            for (const auto& run : paragraph.runs) {
                const std::string_view content = clipped(run, runAt);
                if (content.empty()) continue;
                const auto emit = [&](std::string_view piece, bool kept = false) {
                    if (piece.empty()) return;
                    // A quote's text is the prompt's quote (quoteLook): the regular weight, the person's bubble and the AI's
                    // alike (Glenn, 2026-11-30: "Please do not do quoted text in bold when i double click in my prompt
                    // window, nor in my bubble after i go enter"), all of it in the muted ink.
                    const auto role = quoted ? quoteRole() :
                        bold && run.role == PrKitTextRole_Body ? PrKitTextRole_Strong : run.role;
                    auto runStyle = textStyle(static_cast<PrKitTextRole>(role), tone);
                    // Keep Markdown in the paragraph's line flow. The kit's default monospace role is nonwrapping.
                    // A code line's indent is kept whole on its line (codeLines): no break after it.
                    // The cast: a conditional of two of the kit's enumerators is the enum's underlying type, which
                    // MSVC's /W4 reports as a narrowing (C4244) and /WX fails (nightly windows-from-source).
                    runStyle.wrap = static_cast<PrKitWrap>(kept ? PrKitWrap_Nowrap : PrKitWrap_Wrap);
                    const auto span = prKitText(kit, text, {}, runStyle);
                    const auto ordinary = run.inlineCode ? style.codeInk.value_or(plain) : plain;
                    const auto color = speaker == EntryKind::Bus ? style.busInk :
                        run.href.empty() ? ordinary : style.linkInk.value_or(look.tabs.selectedFill);
                    ink(span, color, true, gain);
                    if (quoted) {
                        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, span));
                        auto colors = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
                        colors.color = quoteLook().text;
                        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &colors);
                        prLayoutTreeFrameSetStyle(tree, span, prLayoutStyleIntern(tree, &record));
                        quoteLinePitch(span);
                    }
                    if (run.inlineCode && !quoted) inlineCodeLook(span);
                    // Emphasis keeps the weight of the text around it: italic at that weight, as
                    // the prompt draws it while it is typed (promptStyledBuffer); strong emphasis is bold italic everywhere.
                    else if (!quoted && (run.emphasized || (bold && run.role == PrKitTextRole_BodyItalic)))
                        setFace(span, kit->theme.types[PrKitTextRole_Strong].weight, true);
                    const auto leaf = prLayoutTreeFrameText(tree, span, 0, sv(piece));
                    if (trail) {
                        const auto offset = source.find(piece, sourceOffset);
                        if (offset != source.npos) {
                            if (!quoted) glyphLight(leaf, offset, *trail, color);
                            sourceOffset = offset + piece.size();
                        }
                    }
                    if (!run.href.empty()) view.selection.link(leaf, run.href);
                };
                const std::size_t start = drawnAt;
                const bool split = orphanAt != std::string_view::npos && orphanAt >= start &&
                    orphanAt < start + content.size();
                // A code block's lines, each line's indent (its leading spaces and tabs) its own span that does not
                // wrap: a line too long for the width wraps inside its code, never after its indent, which would
                // leave a line of spaces alone and the code at the left edge. The bytes are the source's.
                const auto codeLines = [&](std::string_view piece, bool lineStart) {
                    // Lines with no indent stay in one span with the lines around them; a span ends only at an indent.
                    std::string_view pending = piece.substr(0, 0);
                    while (!piece.empty()) {
                        if (lineStart) {
                            const auto indent = std::min(piece.find_first_not_of(" \t"), piece.size());
                            const auto feed = piece.find('\n');
                            if (indent > 0 && !(feed != std::string_view::npos && feed < indent)) {
                                emit(pending);
                                emit(piece.substr(0, indent), true);
                                piece.remove_prefix(indent);
                                pending = piece.substr(0, 0);
                            }
                        }
                        const auto feed = piece.find('\n');
                        const auto line = feed == std::string_view::npos ? piece.size() : feed + 1;
                        pending = std::string_view(pending.empty() ? piece.data() : pending.data(), pending.size() + line);
                        piece.remove_prefix(line);
                        lineStart = feed != std::string_view::npos;
                    }
                    emit(pending);
                };
                if (paragraph.codeBlock && !split) {
                    codeLines(content, codeLineStart);
                    codeLineStart = content.ends_with('\n');
                } else if (split && orphanAt > start) {
                    emit(content.substr(0, orphanAt - start));
                    forceLineBreak(text);
                    emit(content.substr(orphanAt - start));
                } else if (split) {
                    forceLineBreak(text);
                    emit(content);
                } else {
                    emit(content);
                }
                drawnAt += content.size();
            }

            if (quoted && !isQuote(i + 1) && quoteStyle().marks) punctuation(text, "”");
            // A code line too long for the width goes on under a hanging indent, so its next line reads as its own and
            // not as the next line of the code.
            if (paragraph.codeBlock) {
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, text));
                auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
                font.textIndent = px(kCodeHangingEm * em);
                font.textIndentFlags = PrLayoutTextIndentFlag_Hanging | PrLayoutTextIndentFlag_EachLine;
                record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &font);
                prLayoutTreeFrameSetStyle(tree, text, prLayoutStyleIntern(tree, &record));
            }
            // A code block keeps the reply's whole width, as before the measure: its lines are never wrapped by the
            // prose measure (Rowan's review of the measure, 2026-12-02).
            if (speaker == EntryKind::AI && !paragraph.codeBlock)
                placeReplyMeasure(text, tab, proseIndent(paragraph, quoted));
            else if (paragraph.depth) {
                PrKitPlace content{};
                content.minWidth = prKitPx(0);
                content.flex = PrKitFlex_Fill;
                prKitPlace(kit, text, content);
            }
            // A list item's selectable text is its own: the marker (•, 1., 10., a task box) and the space after it are
            // the gutter's, outside the selection, so a double-click, a drag and a copy all leave them out.
            select(text);
            spaceAbove(i, block);
        }
        if (speaker == EntryKind::AI && !usage && (!entryPiece || entryPiece->index == 0))
            seatReply(column, paragraphs);
    }

    void switchLabel(PrLayoutNode bubble, const Entry& entry) {
        const std::string_view text = entry.text;
        const auto start = kAccountSwitchPrefix.size();
        const std::size_t end = entry.accountEmailEnd;
        const auto body = textStyle(PrKitTextRole_Body, kStatusTone);
        if (!text.starts_with(kAccountSwitchPrefix) || end <= start || end > text.size() ||
                (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80)) {
            label(bubble, text, body);
            return;
        }
        // Keep the address in one wrapping paragraph. A local inline color leaves the Kit theme's control colors alone.
        const auto paragraph = prKitText(kit, bubble, {}, body);
        prLayoutTreeFrameText(tree, paragraph, 0, sv(text.substr(0, start)));
        auto run = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, paragraph));
        run.groups[PrLayoutGroup_Box] = prLayoutStyleDefault().groups[PrLayoutGroup_Box];
        auto ink = prLayoutColorStyleRecord(tree, run.groups[PrLayoutGroup_Color]);
        ink.color = prColor16FromColor(rgb(look.transcriptStyle.switchEmailInk));
        run.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &ink);
        const auto address = prLayoutTreeFrameElement(tree, paragraph, 0, prLayoutStyleIntern(tree, &run));
        prLayoutTreeFrameText(tree, address, 0, sv(text.substr(start, end - start)));
        prLayoutTreeFrameText(tree, paragraph, 0, sv(text.substr(end)));
    }

    // The harness of the tab's AI compacts its context now, with nothing of the AI's growing after the transcript: the
    // "Compacting…" bubble stands at the transcript's foot (docs/compaction.md).
    bool compactionAtFoot(const Tab& tab) const {
        if (!view.compacting || !view.compacting(tab.id)) return false;
        const std::string* growing = view.growing ? view.growing(tab.id) : nullptr;
        return growing == nullptr || growing->empty();
    }

    // One item, keyed by its tab and place, so that it keeps its node and its set text as the items in sight change.
    PrLayoutNode declareItem(PrLayoutNode column, const Tab& tab, const TranscriptItems& items, std::size_t i,
            uint64_t base) {
        const EntryPiece& piece = items.pieces[i];
        // A long entry's first piece keeps the key an entry laid out whole has; each other piece has its own.
        const PrUiKey key = piece.index == 0 ? prHashMixKeys(base | 2, items.first[i]) :
            prHashMixKeys(prHashMixKeys(base | 2, items.first[i]), piece.index);
        const Entry& e = tab.transcript[items.first[i]];
        switch (e.kind) {
            case EntryKind::Bus: {
                // A bus message, always whole (Glenn, 2026-11-29: "I would like AI messages sent between them just to show
                // up in full. I don't want to see the expandable summary OK?"): a short label, "message from <sender>",
                // above its body, the label and the body in the bus ink.
                const auto row = element(column, Part::ReplyRow, 0, key);
                const auto bubble = element(row, Part::Bubble);
                std::string_view body = e.text;
                const auto separator = body.find('\n');
                if (separator != body.npos) {
                    const auto sender = label(bubble, busLabel(body.substr(0, separator)), textStyle(PrKitTextRole_Meta, kChatTone));
                    ink(sender, look.transcriptStyle.busInk);
                    view.selection.paragraph(sender, prColor16FromColor(faded(rgb(look.prompt.selection), look.ui.transcript_selection_opacity)));
                    body.remove_prefix(separator + 1);
                }
                message(bubble, body, e.kind);
                return row;
            }
            case EntryKind::Person:
            case EntryKind::AI:
            case EntryKind::Notice: {
                PrLayoutNode entry = element(column, e.kind == EntryKind::Person ? Part::Entry :
                    continues(items, i) ? Part::ContinuedReply : Part::ReplyRow, 0, key);
                // A long entry's next piece stands as its paragraphs, lines and rows do: the column's gap above it is
                // taken back to theirs (gapAbove).
                if (piece.index > 0) {
                    auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, entry));
                    auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
                    box.margin[PrRectSide_Top] = px(gapAbove(items, i) - look.ui.entry_gap * k());
                    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
                    prLayoutTreeFrameSetStyle(tree, entry, prLayoutStyleIntern(tree, &record));
                }
                const std::string_view switched = switchLine(e);
                // A person's bubble is made once its images stand in the entry above it (sentPictures), and only when
                // text is left for it.
                const bool compaction = e.kind == EntryKind::Notice && e.compaction;
                PrLayoutNode bubble = e.kind == EntryKind::AI ? element(entry, Part::AssistantMessage) :
                    e.kind == EntryKind::Person ? kPrLayoutNodeNone :
                    element(entry, compaction ? Part::CompactionBubble :
                        switched.empty() ? Part::CaptionBubble : Part::SwitchBubble);
                if (compaction) {
                    // A compaction: one line, bold white in the light blue bubble (Glenn, 2026-12-01: "Can we have compacting
                    // as a green bubble?", "bold white text"). The last one shown, while the harness compacts again
                    // with nothing after it, reads "Compacting…" in its place: two in a row are one bubble whose words
                    // change, never two stacked (compactionAtFoot; docs/compaction.md).
                    const auto& words = look.transcriptStyle.compaction;
                    // The merged session's marker (/merge, docs/merge.md) reads "Merging" for good, never "Compacting…";
                    // /close all's fresh session's reads "Closed all".
                    bool closedAll = false;
                    const bool merging = !sync::merge::bubbleLabels(e.text, &closedAll).empty();
                    const bool again = !merging && i + 1 == items.first.size() && compactionAtFoot(tab);
                    ink(label(bubble, merging ? (closedAll ? words.closedAll : words.merging) : again ? words.running : words.done,
                              textStyle(PrKitTextRole_Strong, kChatTone)),
                        look.transcriptStyle.compaction.ink);
                } else if (!switched.empty()) {
                    // The account switch: one line, "Switched to <email>", bold white in the blue bubble (Glenn,
                    // 2026-11-30: "light blue, bold white text", "Switched to <account email>").
                    ink(label(bubble, switched, textStyle(PrKitTextRole_Strong, kChatTone)), look.colors.switch_ink);
                } else if (e.kind == EntryKind::Notice && e.accountEmailEnd) {
                    switchLabel(bubble, e);
                } else if (e.kind == EntryKind::Notice && e.detailStart) {
                    detailNotice(bubble, tab, items.first[i], e);
                } else if (e.kind == EntryKind::Notice) {
                    message(bubble, e.text, EntryKind::Notice);
                } else {
                    double gain = 1;
                    if (e.kind == EntryKind::Person && !prUiUserPreferences(ui).reducedMotion) {
                        const auto& style = look.transcriptStyle;
                        const double peak = std::clamp(prUiDisplay(ui).headroom, 1.f, style.personFlashPeak);
                        for (const auto& flash : view.sentFlashes) {
                            if (flash.tab != tab.id || flash.generation != tab.transcriptGeneration ||
                                items.first[i] < flash.first || flash.text != e.text) continue;
                            const double remaining = std::clamp(1 - (view.time - flash.since) / style.personFlashSeconds, 0.0, 1.0);
                            gain = std::round(128 * (1 + (peak - 1) * remaining * remaining)) / 128;
                            view.energyAnimating |= gain > 1;
                        }
                    }
                    // The AI's text with what goes on its block (joinedReply): the entries of the item, and the text still
                    // growing when it goes on too and this is the last item (growingJoins).
                    const bool withGrowing = e.kind == EntryKind::AI && growingJoins && i + 1 == items.first.size();
                    const bool joined = e.kind == EntryKind::AI && (items.count[i] > 1 || withGrowing);
                    std::vector<std::pair<std::size_t, std::size_t>> starts;
                    std::string whole = joined ? joinedReply(tab, items.first[i], items.count[i],
                        withGrowing ? view.growing(tab.id) : nullptr, &starts) : std::string();
                    // A link still arriving at the growing end waits (chatShownWhileGrowing); what closed before stays.
                    if (withGrowing) whole.resize(std::max(chatShownWhileGrowing(whole), starts.back().second));
                    // The light of the text that just arrived (View::replyTrail), by its bytes in its entry, or in the
                    // growing text: placed where that starts in the joined text.
                    const auto& reply = view.replyTrail;
                    const View::GlyphTrail* trail = nullptr;
                    View::GlyphTrail shifted;
                    if (e.kind == EntryKind::AI && reply.tab == tab.id && reply.generation == tab.transcriptGeneration &&
                            !reply.ranges.empty()) {
                        if (!joined && items.first[i] == reply.entry) trail = &reply;
                        for (const auto& [startEntry, at] : starts) {
                            if (startEntry != reply.entry) continue;
                            shifted = reply;
                            for (auto& range : shifted.ranges) { range.start += at; range.end += at; }
                            trail = &shifted;
                        }
                    }
                    const auto compact = e.kind == EntryKind::Person ? view.attachmentLabels.find({tab.id, e.text}) : view.attachmentLabels.end();
                    const std::string& label = compact == view.attachmentLabels.end() ? e.text : compact->second;
                    const std::string text = e.kind == EntryKind::Person ? sentPictures(entry, tab, e.text, label) :
                        joined ? whole : label;
                    if (e.kind == EntryKind::Person && (!text.empty() || text == label))
                        bubble = element(entry, Part::PersonBubble);
                    if (e.kind == EntryKind::Person && text == label)
                        balanceSentBubble(bubble, tab, text);
                    if (e.kind != EntryKind::Person || !text.empty())
                        message(bubble, text, e.kind, gain, trail, &tab, items.first[i],
                            piece.count > 1 && !joined ? &piece : nullptr);
                }
                return entry;
            }
            case EntryKind::Tool:
                break;
        }
        // A run of tool lines is one compact work group: only its latest work_lines lines, each one line cut at the
        // last whole character that fits, with no mark. A double-click on any of them quotes the whole group, every
        // line (ChatSelection::quoteAs; Glenn, 2026-11-30: "You double click on text in output window, it quotes it.").
        PrLayoutNode tools = element(column, Part::Tools, 0, key);
        view.workNodes.push_back(tools);
        if (look.transcriptStyle.toolChevron) {
            const auto& settings = look.transcriptStyle;
            const auto chevron = prKitPathIcon(kit, tools,
                {.key = prHashString(sv("tool-chevron"), 0), .path = prKitIconPath(kit, PrStudioIconKind_ChevronRight),
                 .color = rgb(settings.toolChevronInk), .stroked = true},
                {.size = settings.toolChevronSize * k(), .tone = kStatusTone, ._pad = {}});
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, chevron));
            auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            box.position = PrLayoutPosition_Absolute;
            box.inset[PrRectSide_Left] = px(settings.captionPaddingX * k());
            box.inset[PrRectSide_Top] = px(settings.captionPaddingY * k());
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            prLayoutTreeFrameSetStyle(tree, chevron, prLayoutStyleIntern(tree, &record));
        }
        PrKitTextStyle line = textStyle(PrKitTextRole_Mono, kStatusTone);
        line.wrap = PrKitWrap_Clip;
        const float panelPadding = look.transcriptStyle.conversationPanel ? leftEdgeInset(look, k()) + look.ui.bubble_padding_x * k() : 0;
        const float chevron = look.transcriptStyle.toolChevron ?
            (look.transcriptStyle.toolChevronSize + look.transcriptStyle.toolChevronGap) * k() : 0;
        const float room = std::max(0.f, (items.width - panelPadding) * look.transcriptStyle.replyWidth / 100 -
            2 * look.transcriptStyle.captionPaddingX * k() - chevron - 2);
        const std::uint32_t shown = std::min(items.count[i], workLines());
        std::string whole;
        for (std::uint32_t t = 0; t < items.count[i]; ++t) {
            if (t) whole += '\n';
            whole += workLabel(tab.transcript[items.first[i] + t].text);
        }
        for (std::uint32_t t = items.count[i] - shown; t < items.count[i]; ++t)
            view.selection.quoteAs(workLine(tools, tab.transcript[items.first[i] + t].text, line, room), whole);
        return tools;
    }

    // The most lines a work group shows (transcript_style.work_lines).
    std::uint32_t workLines() const {
        return std::uint32_t(std::clamp(look.transcriptStyle.workLines, 1.f, 20.f));
    }

    // What a tool line shows, uncut: its tool's compact label, or its tool's prompt and its text.
    std::string workLabel(std::string_view summary) const {
        const auto separator = summary.find(": ");
        const auto& prompts = look.transcriptStyle.toolPrompts;
        const auto tool = summary.substr(0, separator);
        const auto prompt = prompts.find(tool);
        const auto& previews = look.transcriptStyle.toolPreviews;
        const auto format = previews.find(tool);
        if (format != previews.end() && separator != summary.npos)
            return compactToolLabel(format->second, summary.substr(separator + 2));
        if (separator != summary.npos && prompt != prompts.end())
            return prompt->second + std::string(summary.substr(separator + 2));
        return std::string(summary);
    }

    // One tool line of a work group under `parent`, as the transcript shows it: its tool's prompt or compact label, in
    // its tool's ink, and its links, cut to fit `room` at the last whole character, with no mark.
    PrLayoutNode workLine(PrLayoutNode parent, std::string_view summary, PrKitTextStyle line, float room) {
        const auto separator = summary.find(": ");
        const auto& prompts = look.transcriptStyle.toolPrompts;
        const auto tool = summary.substr(0, separator);
        const bool customPrompt = separator != summary.npos && prompts.find(tool) != prompts.end();
        const bool readPath = tool == "Read" && separator != summary.npos;
        const auto full = workLabel(summary);
        const auto preview = ellipsize(full, room, [&](std::string_view text) { return menuTextWidth(text, PrKitTextRole_Mono); }, "");
        const auto node = toolLine(parent, full, preview, line);
        const auto& style = look.transcriptStyle;
        const auto toolInk = style.toolInks.find(tool);
        ink(node, toolInk != style.toolInks.end() ? toolInk->second :
            readPath ? style.readPathInk.value_or(style.linkInk.value_or(look.tabs.selectedFill)) :
            style.commandInk.value_or(customPrompt ? style.ink : style.statusInk));
        view.selection.paragraph(node, prColor16FromColor(faded(rgb(look.prompt.selection), look.ui.transcript_selection_opacity)));
        return node;
    }

    // A tool line: `preview`, which is `full` or `full` cut to fit (ellipsize). Its links are the
    // bubbles' (chatLinks over `full`), each in the link ink and opening its whole URL when pressed, as a bubble's
    // link does (ChatSelection::link), cut or not. A line with none is one label.
    PrLayoutNode toolLine(PrLayoutNode tools, const std::string& full, const std::string& preview, PrKitTextStyle line) {
        if (!look.transcriptStyle.markdown) return label(tools, preview, line);
        auto found = view.toolLinks.find(full);
        if (found == view.toolLinks.end()) {
            if (view.toolLinks.size() >= 512) view.toolLinks.clear();
            found = view.toolLinks.emplace(full, chatLinks(full, true)).first;
        }
        const auto& links = found->second;
        if (links.empty()) return label(tools, preview, line);
        // The part of `full` the preview still shows: all of it, or the prefix before a cut (and its mark, if any).
        static constexpr std::string_view kDots = "\xE2\x80\xA6";
        const std::string_view whole = full;
        const std::size_t kept = whole.starts_with(preview) ? preview.size() :
            preview.ends_with(kDots) && whole.starts_with(std::string_view(preview).substr(0, preview.size() - kDots.size())) ?
            preview.size() - kDots.size() : 0;
        const std::string_view text = preview;
        const auto node = prKitText(kit, tools, {}, line);
        const auto color = look.transcriptStyle.linkInk.value_or(look.tabs.selectedFill);
        std::size_t at = 0;
        for (const auto& link : links) {
            if (link.start >= kept) break;
            if (link.start > at) prLayoutTreeFrameText(tree, node, 0, sv(text.substr(at, link.start - at)));
            const auto end = std::min(link.end, kept);
            const auto span = prKitText(kit, node, {}, line);
            ink(span, color, true);
            view.selection.link(prLayoutTreeFrameText(tree, span, 0, sv(text.substr(link.start, end - link.start))), link.href);
            at = end;
        }
        if (at < text.size()) prLayoutTreeFrameText(tree, node, 0, sv(text.substr(at)));
        return node;
    }

    void transcript(PrLayoutNode window) {
        PrLayoutNode scroller = element(window, Part::Transcript, PrUiFlag_Scrollable);
        PrLayoutNode column = element(scroller, look.transcriptStyle.conversationPanel ? Part::PanelColumn : Part::Column);
        bool flushTop = false;
        transcriptFlush_ = false;
        if (look.transcriptStyle.conversationPanel) {
            // Prax repeats the round when either height changes. Moving the gap inside the scrolling
            // column on overflow keeps the threshold stable and lets history reach the divider.
            PrVec2 content{}, viewport{};
            prUiExtent(ui, column, PrUiAxisFlag_Y, &content);
            prUiExtent(ui, scroller, PrUiAxisFlag_Y, &viewport);
            flushTop = content.y > viewport.y;
            transcriptFlush_ = flushTop;
            if (flushTop) {
                prLayoutTreeFrameSetStyle(tree, scroller, style(ui, look, Part::Transcript, true));
                prLayoutTreeFrameSetStyle(tree, column, style(ui, look, Part::PanelColumn, true));
            }
        }
        if (model.tab_count() == 0) {
            // A refusal's card says it in the window's middle (disconnectedCard), so the notice steps aside for it.
            if (view.refusal.empty())
                caption(wholeWindowLine("no_tabs"), view.notice, textStyle(PrKitTextRole_Body, kStatusTone, PrKitTextAlign_Center));
            view.transcript = scroller;
            return;
        }
        const Tab& tab = model.tab(model.active());
        followSession(tab);
        const std::string* growing = view.growing ? view.growing(tab.id) : nullptr;
        const bool sending = std::any_of(view.outgoing.begin(), view.outgoing.end(),
            [&](const auto& bubble) { return view.showsOutgoing(bubble, tab.id) && !bubble.hidden; });
        if (look.transcriptStyle.conversationPanel)
            view.conversation = column = element(column, Part::Conversation);
        const bool switched = view.shown != tab.id;
        // Text was just cut to fit this tab's prompt: the transcript goes to its end, where the line saying so shows.
        const bool toCut = (view.cutFollow && view.cutTab == tab.id) || view.followEndTab == tab.id;
        if (keepScroll(scroller, tab.id))
            prUiFollowEnd(ui, scroller);
        if (toCut) {
            // Past the end, which layout clamps to the end of the content this round makes (as keepScroll goes there).
            prLayoutNodeSetScroll(tree, scroller, PrLayoutVec{prLayoutUnitFromPx(0), PrLayoutUnit{INT32_MAX}});
            if (view.cutTab == tab.id) view.cutFollow = false;
            if (view.followEndTab == tab.id) view.followEndTab.reset();
        }
        view.transcript = scroller;
        // The kit's labels and text area wrap, breaking inside a word that fits no line (PrKitWrap_Wrap, kit_theme.h
        // 99), so a long URL or token wraps inside its box instead of running past it. A tool line never wraps: it is
        // one compact line, cut at the column's edge, and tool lines in a row stand together, close.
        // Only the items in sight are declared, with a screen's height either side, and spacers for the rest
        // (TranscriptItems): a round's cost does not grow with the transcript.
        TranscriptItems& items = itemsOf(tab);
        measure(items, switched);
        items.column = column;
        const float viewport = std::max(view.extent.y, 1.0f);
        float offset = 0;
        bool atEnd = true;
        if (switched) {
            atEnd = tab.id >= view.scrolls.size() || view.scrolls[tab.id] == View::kAtEnd;
            offset = atEnd ? 0 : view.scrolls[tab.id];
        } else {
            PrLayoutScrollInfo info{};
            if (prLayoutNodeScrollInfo(tree, scroller, &info) && info.scrollContainer) {
                offset = prLayoutUnitToPx(info.offset.y);
                atEnd = info.offset.y.raw >= info.range.bottom.raw;
            }
        }
        atEnd = atEnd || toCut;
        auto& reply = view.replyTrail;
        expire(reply);
        if (switched || reply.generation != tab.transcriptGeneration || reply.tab != tab.id) {
            reply = {};
            reply.tab = tab.id;
            reply.generation = tab.transcriptGeneration;
            reply.entry = tab.transcript.size();
            reply.bytes = growing ? growing->size() : 0;
        }
        if (atEnd)
            prLayoutTreeFrameSetStyle(tree, scroller, style(ui, look, Part::TranscriptAtEnd, flushTop));
        const float columnInset = look.transcriptStyle.conversationPanel ?
            (flushTop ? look.ui.footer_padding * k() : 0) : look.ui.column_inset * k();
        items.inset = columnInset;
        // Hide mode just changed (toggleHideMode): the view stands again on the entry that was at its top, as far
        // into it as it was; where that entry is hidden now, on the first entry after it that shows. With none after
        // it, the view goes to the end.
        bool fromTop = false;
        if (tab.id < view.hideAnchors.size() && view.hideAnchors[tab.id]) {
            const HideAnchor anchor = *view.hideAnchors[tab.id];
            view.hideAnchors[tab.id].reset();
            float y = columnInset;
            std::size_t i = 0;
            while (i < items.first.size() && items.first[i] + items.count[i] <= anchor.entry)
                y += heightOf(items, i++, tab);
            if (i < items.first.size()) {
                if (items.first[i] <= anchor.entry) {
                    float tall = 0;     // the entry's items: a long entry's pieces
                    for (std::size_t j = i; j < items.first.size() && items.first[j] == items.first[i]; ++j)
                        tall += heightOf(items, j, tab);
                    y += std::clamp(anchor.into, 0.0f, std::max(tall - 1, 0.0f));
                }
                offset = y;
                prLayoutNodeSetScroll(tree, scroller, {prLayoutUnitFromPx(0), prLayoutUnitFromPx(offset)});
                prLayoutTreeFrameSetStyle(tree, scroller, style(ui, look, Part::Transcript, flushTop));
                atEnd = false;
                fromTop = true;
            } else if (!atEnd) {
                prLayoutNodeSetScroll(tree, scroller, PrLayoutVec{prLayoutUnitFromPx(0), PrLayoutUnit{INT32_MAX}});
                prLayoutTreeFrameSetStyle(tree, scroller, style(ui, look, Part::TranscriptAtEnd, flushTop));
                atEnd = true;
            }
        }
        if (auto target = view.selection.reveal; target && !view.selection.visible(*target)) {
            offset = columnInset;
            size_t i = 0;
            for (; i < items.first.size() && items.first[i] < target->entry; ++i)
                offset += heightOf(items, i, tab);
            // In a long entry, down to the piece that holds the block's paragraph (a block a paragraph, images aside).
            if (i < items.first.size() && items.first[i] == target->entry && items.pieces[i].count > 1) {
                const auto& paragraphs = view.markdown.get(tab.transcript[target->entry].text, false);
                std::size_t p = 0;
                for (std::size_t blocks = 0; p < paragraphs.size(); ++p) {
                    if (!paragraphs[p].image.empty()) continue;
                    if (blocks++ == target->part) break;
                }
                for (; i + 1 < items.first.size() && items.first[i + 1] == target->entry; ++i) {
                    const auto& to = items.pieces[i].to;
                    if (p < to.paragraph || (p == to.paragraph && to.at > 0)) break;
                    offset += heightOf(items, i, tab);
                }
            }
            prLayoutNodeSetScroll(tree, scroller, {prLayoutUnitFromPx(0), prLayoutUnitFromPx(offset)});
            atEnd = false;
        }
        // The find bar's current match, scrolled to when it changed and its item stands outside the view; the view then
        // reveals its very line (lightMatches).
        if (view.find.open && view.find.tab == tab.id) {
            const bool stale = std::exchange(view.findStale, false);
            if (stale) view.find.matches.forget();
            refreshFind(tab, stale);

            const auto* current = view.find.matches.current();
            if (view.find.reveal && current) {
                float top = columnInset, bottom = top;
                // A long entry's piece holding the match (EntryPiece), counting the matches in its pieces in order.
                std::uint32_t seen = 0;
                const ChatMarkdown* paragraphs = nullptr;
                for (size_t i = 0; i < items.first.size() && items.first[i] <= current->entry; ++i) {
                    if (items.first[i] == current->entry && items.pieces[i].count > 1) {
                        if (!paragraphs) paragraphs = &view.markdown.get(tab.transcript[items.first[i]].text, false);
                        if (seen > current->ordinal) break;
                        seen += pieceMatches(*paragraphs, items.pieces[i], view.find.matches.query());
                    }
                    top = bottom;
                    bottom += heightOf(items, i, tab);
                    if (paragraphs && seen > current->ordinal) break;
                }
                PrLayoutScrollInfo info{};
                float shown = offset;
                if (atEnd && prLayoutNodeScrollInfo(tree, scroller, &info) && info.scrollContainer)
                    shown = prLayoutUnitToPx(info.offset.y);
                if (top < shown || bottom > shown + viewport) {
                    offset = std::max(0.0f, top - viewport / 3);
                    prLayoutNodeSetScroll(tree, scroller, {prLayoutUnitFromPx(0), prLayoutUnitFromPx(offset)});
                    atEnd = false;
                }
            }
        }
        // The AI's text still growing (the open entry): its light set before the items are declared, since the last
        // item draws it when it goes on that item's block (growingJoins).
        const bool grows = growing != nullptr && !growing->empty();
        if (grows) {
            if (reply.entry != tab.transcript.size() || growing->size() < reply.bytes) {
                reply.entry = tab.transcript.size();
                reply.bytes = 0;
                reply.ranges.clear();
            }
            if (growing->size() > reply.bytes) {
                lightNewText(reply, *growing, reply.bytes, growing->size());
                reply.bytes = growing->size();
            }
        }
        // Growing text that goes on the AI's block before it (Entry::continues), with nothing shown between, draws in
        // that block's item, as one text with it: a link cut by the server reads whole while it still grows, and
        // nothing moves when it closes and joins that item as its entry.
        growingJoins = grows && view.growingContinues && view.growingContinues(tab.id) && !items.first.empty() &&
            items.entries == tab.transcript.size() && tab.transcript[items.first.back()].kind == EntryKind::AI &&
            items.pieces.back().count == 1;     // a whole item, not a long one
        declareItems(column, tab, items, atEnd, offset, viewport, columnInset, fromTop);
        lightMatches(tab, items);
        // Track what this frame declares after the transcript. The tree's child queries describe the previous
        // committed frame, so they cannot tell us what the current frame has just drawn.
        bool afterTranscript = false;
        const bool drawnInItem = growingJoins && !items.declared.empty() &&
            items.declared.back().first + 1 == items.first.size();
        growingJoins = false;
        // Otherwise after the transcript, a label a paragraph: only its last paragraph is set again as it grows. It
        // joins the transcript, closed, when its block ends.
        const std::size_t shownGrowing = grows ? chatShownWhileGrowing(*growing) : 0;
        if (shownGrowing != 0 && !drawnInItem) {
            // Growing under the AI's last text with nothing shown between, it reads on as one reply in both modes.
            const bool continued = !items.first.empty() &&
                tab.transcript[items.first.back()].kind == EntryKind::AI;
            // Peer talk growing shows nothing in hide mode from its first word (docs/peer-talk.md): never drawn and
            // then taken away. A question that ends its turn shows once it closes and the turn is over (itemsOf).
            const bool folded = view.hideMode && look.transcriptStyle.hideModeFoldsPeerTalk && view.growingPeer &&
                view.growingPeer(tab.id);
            if (!folded) {
                message(element(element(column, continued ? Part::ContinuedReply : Part::ReplyRow), Part::AssistantMessage),
                    std::string_view(*growing).substr(0, shownGrowing), EntryKind::AI, 1, &reply, &tab,
                    tab.transcript.size());
                afterTranscript = true;
            }
        }
        if (auto target = view.selection.reveal) {
            if (auto node = view.selection.visible(*target)) {
                prUiReveal(ui, node, PrUiScrollBehavior_Instant);
                view.selection.reveal.reset();
            }
        }
        // The harness compacts the AI's context: one light blue bubble, "Compacting…", under what the transcript shows, in
        // hide mode too; its end stores the entry that stands in this place as "Compacted". With a compaction already
        // the last item shown and nothing after it, that bubble says "Compacting…" instead (declareItem), so two in a
        // row never stack (docs/compaction.md; models/Compaction.tla OneBubble).
        if (view.compacting && view.compacting(tab.id)) {
            const bool lastIsCompaction = !items.first.empty() && tab.transcript[items.first.back()].compaction &&
                compactionAtFoot(tab);
            if (!lastIsCompaction) {
                afterTranscript = true;
                const auto bubble = element(element(column, Part::ReplyRow), Part::CompactionBubble);
                ink(label(bubble, look.transcriptStyle.compaction.running, textStyle(PrKitTextRole_Strong, kChatTone)),
                    look.transcriptStyle.compaction.ink);
            }
        }
        // Keep the reason alongside the conversation if a prompt could not be sent.
        if (!view.problem.empty()) {
            afterTranscript = true;
            message(element(element(column, Part::ReplyRow), Part::CaptionBubble), view.problem, EntryKind::Notice);
        }
        if (view.signInFeedback && view.windowApp.signInAccount.name.empty()) {
            const auto feedback = view.signInFeedback(tab.id);
            if (!feedback.empty()) {
                afterTranscript = true;
                message(element(element(column, Part::ReplyRow), Part::CaptionBubble), feedback, EntryKind::Notice);
            }
        }
        // How much text was cut to fit the prompt, on the tab it was cut on, there too: the transcript went to its end
        // to show it, so it stands just above the prompt.
        if (!view.cut.empty() && view.cutTab == tab.id) {
            afterTranscript = true;
            caption(element(column, Part::ReplyRow), view.cut, textStyle(PrKitTextRole_Body, kNoticeTone));
        }
        // Out of credits: one bubble under everything the transcript shows, in hide mode too, on the AI's left edge as a
        // notice's bubble stands; never an entry, so it never stacks, and it goes when the credits come back
        // (credits_bubble.h, models/OutOfCredits.tla). "Out of credits" bold white, the account that ran out regular
        // white under it, and the reset, when the harness gave one, regular white under that.
        if (const auto credits = view.outOfCredits ? view.outOfCredits(tab.id) : std::nullopt) {
            afterTranscript = true;
            const auto bubble = element(element(column, Part::ReplyRow), Part::CreditsBubble);
            auto line = [&](std::string_view text, PrKitTextRole role) {
                ink(label(bubble, text, textStyle(role, kChatTone)), look.colors.credits_ink);
            };
            line(look.words.credits_out, PrKitTextRole_Strong);
            if (!credits->account.empty()) line(credits->account, PrKitTextRole_Body);
            const std::string resets = resetsAtLine(credits->resetAt, look.words.credits_resets_at,
                                                    view.windowApp.surface.clockNames);
            if (!resets.empty()) line(resets, PrKitTextRole_Body);
        }
        // The person's bubbles not yet in the transcript: queued, sending and held. They stand after the transcript, on
        // the scanner's line, or above it when the strip is too wide to share it (ScannerFit::above).
        bool bubblesDrawn = false;
        const auto personBubbles = [&] {
            // A dashed outline over a bubble, drawn by `paint` (paintPendingOutline); `revision` is what
            // its drawing depends on beyond the bubble's size.
            const auto outlineBubble = [&](PrLayoutNode bubble, PrLayoutPaintFn paint, std::uint64_t revision) {
                auto box = prLayoutBoxStyleDefault();
                box.position = PrLayoutPosition_Absolute;
                box.inset[PrRectSide_Left] = box.inset[PrRectSide_Top] = px(0);
                box.width = box.height = prLayoutLengthPercent(100);
                auto hit = prLayoutColorStyleDefault();
                hit.pointerEvents = PrLayoutPointerEvents_None;
                auto record = prLayoutStyleDefault();
                record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
                record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &hit);
                const auto border = prLayoutTreeFrameReplaced(tree, bubble, 0, prLayoutStyleIntern(tree, &record));
                PrLayoutContent content{};
                content.kind = PrLayoutContentKind_Painter;
                content.painter.context = &view;
                content.painter.paint = paint;
                content.revision = revision;
                prLayoutTreeFrameSetContent(tree, border, &content);
            };
            const auto pendingBubble = [&](const std::string& text) {
                const auto row = element(column, Part::Entry);
                const auto bubble = element(row, Part::PendingBubble);
                const auto& settings = look.transcriptStyle;
                const bool animate = idleAnimation(view.lastInput);
                const double wave = 0.5 - 0.5 * std::cos(view.time * 6.283185307179586 / settings.pendingTextSeconds);
                const double gain = animate ? 1 - settings.pendingTextPulse * wave : 1;
                view.energyAnimating |= animate && settings.pendingTextPulse > 0;
                balanceSentBubble(bubble, tab, text);
                message(bubble, text, EntryKind::Person, gain);

                if (settings.pendingOutlineWidth <= 0) return;
                const bool moving = settings.pendingDashSeconds > 0 && idleAnimation(view.lastInput);
                view.energyAnimating |= moving;
                view.pendingDashStep = moving ? unsigned(64 * std::fmod(view.time, settings.pendingDashSeconds) / settings.pendingDashSeconds) : 0;
                const auto dashHash = prHashMixKeys(
                    std::hash<float>{}(look.ui.pending_dash_length), std::hash<float>{}(look.ui.pending_dash_gap));
                const auto styleHash = prHashMixKeys(
                    prHashMixKeys(std::hash<float>{}(settings.pendingOutlineWidth * k()), std::hash<float>{}(settings.radius * k())),
                    dashHash);
                outlineBubble(bubble, paintPendingOutline,
                    prHashMixKeys(prHashMixKeys(look.prompt.caretInk, view.pendingDashStep), styleHash));
            };
            // A prompt the server holds in its queue shows as a sent bubble, nothing more: there is no third look (Glenn,
            // 2026-12-02: "an extra state was invented for the bubble").
            for (const auto& text : tab.queue) {
                const auto compact = view.attachmentLabels.find({tab.id, text});
                const std::string& shown = compact == view.attachmentLabels.end() ? text : compact->second;
                const auto entry = element(column, Part::Entry);
                const auto left = sentPictures(entry, tab, text, shown);
                if (left.empty() && left != shown) continue;
                const auto bubble = element(entry, Part::PersonBubble);
                if (left == shown) balanceSentBubble(bubble, tab, left);
                if (!left.empty()) message(bubble, left, EntryKind::Person);
            }
            for (const auto& sendingBubble : view.outgoing) {
                if (!view.showsOutgoing(sendingBubble, tab.id) || sendingBubble.hidden) continue;
                const auto entry = element(column, Part::Entry);
                const auto left = sentPictures(entry, tab, sendingBubble.text, sendingBubble.text);
                if (left.empty() && left != sendingBubble.text) continue;
                const auto bubble = element(entry, Part::PersonBubble);
                if (left == sendingBubble.text) balanceSentBubble(bubble, tab, left);
                if (!left.empty()) message(bubble, left, EntryKind::Person);
            }
            if (!tab.held.empty()) pendingBubble(tab.held);
        };
        // The state cursor, on its own line under the last text: the busy one breathes, so frames go on while it shows.
        // Each state has its own look (cursor.h cursorLook): the solid grey cell is Idle's alone, and Lost is the same
        // cell hollow, in the same place, so "stopped" and "unknown" never read alike and a change between them moves
        // nothing.
        const CursorState state = view.cursor ? view.cursor(tab.id) : CursorState::None;
        const CursorLook drawn = cursorLook(state);
        const bool busy = drawn == CursorLook::Pulse;
        const bool outline = drawn == CursorLook::Outline;
        view.breathing = busy && idleAnimation(view.lastInput);
        // The sessions not showing, in a tab behind or in none: when each one's AI starts and stops working, so its
        // sweep keeps its own time whichever session or tab shows (View::scanners, by session). Its strip is drawn
        // settled when it shows again: spread out while working, one cell when not.
        const auto follow = [&](std::uint64_t key, CursorLook away, unsigned agents) {
            // As the showing tab's strip, which these looks move: working, stopped, unknown. A look that draws no strip
            // (none) is not working either: a strip that pulsed settles, never left glowing (re-5627d95c: the pip
            // "never goes away" under the out-of-credits card); red keeps the strip as it was, as the showing tab does.
            if (away == CursorLook::None) {
                const auto kept = view.scanners.find(key);
                if (kept == view.scanners.end() || !kept->second.busy) return;
                away = CursorLook::Grey;
            }
            if (away != CursorLook::Pulse && away != CursorLook::Grey && away != CursorLook::Outline) return;
            const bool working = away == CursorLook::Pulse;
            auto [entry, fresh] = view.scanners.try_emplace(key);
            auto& other = entry->second;
            // Its count waits out the same hold as the showing tab's (ScannerCount), so a strip shown again draws the
            // count that held, never one that came and went while it was away.
            const unsigned heard = working ? std::max(1u, agents) : 1u;
            if (working && (fresh || !other.busy)) other.held.reset(heard, view.time);
            if (working) {
                other.count = other.held.hear(heard, view.time, look.transcriptStyle.scannerCountHold);
                view.breathing |= other.held.waiting();
            }
            if (fresh || away == CursorLook::Outline || working != other.busy) {
                if (working && (fresh || !other.busy)) {
                    other.started = view.time;
                    other.spans.clear();
                }
                other.changed = working ? view.time : -100;
                other.busy = working;
                other.spread = working ? 1.0f : 0.0f;
                if (!working) other.count = 1;
            }
            other.time = view.time;
        };
        const std::uint64_t shownKey = view.scannerKey(tab.id);
        // Command-N's page, its strip the tab's own until the server makes the session: the new session takes it on,
        // so its sweep goes on from the press with nothing restarted (AGENTS.md "Sessions", Command-N).
        if (const auto before = view.scannerTabKeys.find(tab.id); before != view.scannerTabKeys.end() &&
                before->second == std::uint64_t(tab.id) && shownKey != before->second && !view.scanners.contains(shownKey))
            if (const auto page = view.scanners.find(before->second); page != view.scanners.end()) {
                view.scanners.emplace(shownKey, std::move(page->second));
                view.scanners.erase(page);
            }
        std::unordered_set<std::uint64_t> live{shownKey};
        for (std::size_t i = 0; view.cursor && i < model.tab_count(); ++i) {
            const auto id = model.tab(i).id;
            const std::uint64_t key = view.scannerKey(id);
            view.scannerTabKeys[id] = key;
            live.insert(key);
            if (key == shownKey) continue;
            follow(key, cursorLook(view.cursor(id)), view.activeAgents ? view.activeAgents(id) : 1u);
        }
        if (view.sessionScanners) {
            for (const auto& session : view.sessionScanners()) {
                const std::uint64_t key = session.id | View::kSessionScanner;
                if (!live.insert(key).second) continue;     // shown in a tab: followed there
                follow(key, cursorLook(session.state), session.agents);
            }
            // A session no longer live (archived, or gone from the server) keeps no strip: the memory stays bounded.
            std::erase_if(view.scanners, [&](const auto& kept) {
                return (kept.first & View::kSessionScanner) != 0 && !live.contains(kept.first);
            });
            std::erase_if(view.sessionOutputs, [&](const auto& kept) {
                return !live.contains(kept.first | View::kSessionScanner);
            });
        }
        if (view.cursor) {
            std::erase_if(view.scannerTabKeys, [&](const auto& kept) {
                for (std::size_t i = 0; i < model.tab_count(); ++i) if (model.tab(i).id == kept.first) return false;
                return true;
            });
            // A tab key's strip whose tab now shows a session, or is gone, is no one's.
            std::erase_if(view.scanners, [&](const auto& kept) {
                return (kept.first & View::kSessionScanner) == 0 && !live.contains(kept.first);
            });
        }
        auto [scannerEntry, scannerFresh] = view.scanners.try_emplace(shownKey);
        auto& scanner = scannerEntry->second;
        if (outline) {
            // Nothing of a pulse carries over: the strip is one steady cell, and whatever shows after it starts afresh.
            scanner.count = 1;
            scanner.spread = 0;
            scanner.busy = false;
            scanner.changed = -100;
            scanner.time = view.time;
            scanner.spans.clear();
        }
        if (busy || drawn == CursorLook::Grey || outline) {
            const bool reduced = !idleAnimation(view.lastInput);
            // The agents working, as the strip draws them: a count that changes shows only once it has held for
            // scanner_count_hold seconds, so one that comes and goes inside it never adds or removes a lamp (Glenn,
            // 2026-12-01: "phantom flashes of cells in the knight rider bar for a few frames"; ScannerCount in
            // scanner_glow.h). Starting to work shows the count at once.
            const unsigned heard = busy ? std::max(1u, view.activeAgents ? view.activeAgents(tab.id) : 1u) : 1u;
            if (busy && (scannerFresh || !scanner.busy)) scanner.held.reset(heard, view.time);
            const unsigned count = busy ? scanner.held.hear(heard, view.time, look.transcriptStyle.scannerCountHold) : 1u;
            view.breathing |= busy && scanner.held.waiting();
            if (scannerFresh && !outline) {
                scanner.count = count;
                scanner.spread = 1;
                scanner.busy = busy;
                scanner.started = view.time;
                scanner.changed = busy ? view.time : -100;
                scanner.time = view.time;
            }
            if (busy != scanner.busy || (busy && count != scanner.count)) {
                // A pip comes and goes whole: a count that changes while working moves no lamp, so the spread, the
                // sweep's time and the lamps already there stay as they are (scanner_glow.h). Only starting to work
                // spreads the strip out from the cursor.
                if (busy && !scanner.busy) {
                    scanner.started = view.time;
                    scanner.spread = count > scanner.count ? float(scanner.count - 1) / (count - 1) : 1;
                    scanner.spans.clear();
                }
                scanner.changed = view.time;
                scanner.busy = busy;
                if (busy) scanner.count = count;
                scanner.time = view.time;
            }
            const double elapsed = view.time - scanner.changed;
            const float goal = busy || (!reduced && elapsed < look.transcriptStyle.scannerPause) ? 1.f : 0.f;
            const float dt = float(std::max(0.0, view.time - scanner.time));
            scanner.time = view.time;
            scanner.spread += (goal - scanner.spread) * (-std::expm1(-dt / look.transcriptStyle.scannerEase));
            if (reduced || std::abs(scanner.spread - goal) < 0.008f) scanner.spread = goal;
            if (!busy && scanner.spread == 0) scanner.count = 1;
            view.breathing |= !reduced && (scanner.spread != goal || (!busy && elapsed < look.transcriptStyle.scannerPause + look.transcriptStyle.scannerFade));
            PrKitBoxStyle strip{.direction = PrKitDirection_Row, .align = PrKitAlign_Center};
            strip.place.align = PrKitAlign_Start;
            // The strip's first cell starts on the AI's left edge, as its reply text and command blocks do.
            const float panelInset = view.conversation == column ? leftEdgeInset(look, k()) : 0;   // in px, at this zoom
            const float above = caretInset(look.prompt, look.prompt.caretOffsetY, k());
            const float below = caretInset(look.prompt, -look.prompt.caretOffsetY, k());
            const float panelPadding = view.conversation == column ? look.ui.bubble_padding_y * k() : 0;
            // Restrict the Knight Rider strip to at most scanner_share_percent (2/3, matching AI reply text) of the row
            // width; whenever lamps must be clipped, reserve room for the little grey +N popup to the right inside that
            // same width cap.
            const float cellWidth = look.prompt.segmentSize(1).x;
            const float room = view.extent.x * look.prompt.width / 100 - panelInset -
                (view.conversation == column ? look.ui.bubble_padding_x * k() : 0);
            const auto measureBadge = [&](unsigned overflow) -> float {
                if (overflow == 0) return 0.f;
                const std::string text = "+" + std::to_string(overflow);
                if (!view.windowShaper && !fallbackTabShaper)
                    fallbackTabShaper.reset(prTextShaperCreate(PrTextShaperBackend_Default));
                auto* shaper = view.windowShaper ? view.windowShaper : fallbackTabShaper.get();
                if (!tabLayout) tabLayout.reset(prTextLayoutCreate());
                float textWidth = float(text.size()) * cellWidth * k();
                if (shaper && kit->fonts[PrKitTextRole_Meta]) {
                    const PrTextLayoutDesc desc{.text = sv(text), .font = kit->fonts[PrKitTextRole_Meta], .shaper = shaper};
                    prTextLayoutSet(tabLayout.get(), &desc);
                    textWidth = std::ceil(prTextLayoutExtent(tabLayout.get()).x);
                }
                return textWidth + 2.0f * look.transcriptStyle.captionPaddingX * k();
            };
            const float cellPx = cellWidth * k();
            const float gapPx = look.transcriptStyle.scannerGap * k();
            ScannerFit fit = scannerFit(scanner.count, room, cellPx, gapPx, look.ui.scanner_share_percent, 0.0f,
                look.ui.person_bubble_max_percent);
            if (busy && fit.clipped && scanner.count > fit.lamps) {
                for (int pass = 0; pass < 2; ++pass) {
                    const unsigned over = scanner.count > fit.lamps ? scanner.count - fit.lamps : 0;
                    const ScannerFit next = scannerFit(scanner.count, room, cellPx, gapPx,
                        look.ui.scanner_share_percent, measureBadge(over), look.ui.person_bubble_max_percent);
                    const bool same = next.lamps == fit.lamps && next.above == fit.above;
                    fit = next;
                    if (same) break;
                }
            }
            const unsigned lamps = fit.lamps;
            // Pending and sent bubbles share the scanner's row while the strip fits beside person_bubble_max_percent;
            // past that (fit.above), the person's bubbles go first on the lines above so nothing overlaps the strip.
            const bool pending = sending || !tab.queue.empty() || !tab.held.empty();
            // The strip's row is reserved (Glenn, 2026-12-05: "Nothing should go under or over it, for AI text, bubbles
            // or notifications"): it leaves the flow to share its line only with the person's bubbles on the right, so
            // only when the last thing above it is the person's own message. Whatever was drawn after the transcript
            // (a growing reply, "Compacting…", a problem, credits, sign-in feedback, a cut) ends the column on the AI's
            // side, and the strip takes its own line under it, as it does under an AI reply.
            const bool lastIsPerson = !tab.transcript.empty() && tab.transcript.back().kind == EntryKind::Person &&
                !afterTranscript;
            const bool ownLine = (pending && afterTranscript) || (fit.above && (pending || lastIsPerson));
            if (ownLine) {
                personBubbles();
                bubblesDrawn = true;
            }
            const bool followsText = prLayoutNodeFirstChild(tree, column) != kPrLayoutNodeNone;
            strip.place.margin.top = above - (followsText ? look.ui.entry_gap * k() : panelPadding);
            strip.place.margin.bottom = view.conversation == column ? 0 : below;
            const auto row = prKitBox(kit, column, {}, strip);
            // The lamps' glow reaches past their boxes (Builder::glowAround) and takes no room: the row is a stacking context
            // of its own, so a lamp's stacking level orders it among its neighbours alone and the bubbles' stays above.
            const float glowRoom = std::ceil(std::max(look.ui.scanner_glow_radius, look.ui.cursor_glow_radius) * k() * 1.5f);
            if ((pending || lastIsPerson) && !ownLine) {
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, row));
                auto& group = record.groups[PrLayoutGroup_Box];
                auto box = prLayoutBoxStyleRecord(tree, group);
                box.position = PrLayoutPosition_Absolute;
                // Its left edge stands out by the glow's room and its padding takes it back, so the lamps stand where
                // they did and the cut below leaves the first lamp's glow whole.
                box.inset[PrRectSide_Left] = px(panelInset - glowRoom);
                box.padding[PrRectSide_Left] = px(glowRoom);
                box.inset[PrRectSide_Right] = px(look.ui.bubble_padding_x * k());
                box.margin[PrRectSide_Bottom] = px(0);
                box.inset[PrRectSide_Bottom] = px(below);
                // Cut across only, never up or down, so the glow above and below the lamps stays.
                box.overflowX = PrLayoutOverflow_Clip;
                box.overflowY = PrLayoutOverflow_Visible;
                group = prLayoutBoxStyleIntern(tree, &box);
                prLayoutTreeFrameSetStyle(tree, row, prLayoutStyleIntern(tree, &record));
            }
            glowAround(row, {}, 0, 0, nullptr, 0);
            const auto& settings = look.transcriptStyle;
            const float gain = std::clamp(prUiDisplay(ui).headroom, 1.0f, settings.scannerPeak);
            // The sweep's time: seconds since this AI began working (View::scanners), whichever tab showed meanwhile, or
            // since the restart after the last nudge, which starts it again from the left. From the nudge to the restart
            // the strip is the nudge's: its flash fading to dark, then dark (ScannerNudge). Reduced motion draws neither
            // and restarts the sweep at the nudge, as it always did.
            const double until = busy ? view.time : scanner.changed;
            const ScannerNudge nudge = scannerNudge(reduced);
            const double sinceNudge = view.time - scanner.nudged;
            const bool nudging = scanner.nudged <= view.time && nudge.holds(sinceNudge);
            const double running = std::max(0.0, until - nudge.origin(scanner.started, scanner.nudged, until));
            view.breathing |= nudging;
            const double cycle = reduced ? 0.25 : running / settings.scannerSeconds;
            const double phase = cycle - std::floor(cycle);
            // A lamp added or removed mid-cycle changes what the head crosses from the next cycle on (scanner_glow.h).
            // The afterglow reaches back at most decay * ln 510 seconds: keep the spans of those cycles.
            const double reach = look.ui.scanner_decay_seconds * std::log(2.0 * 255) / settings.scannerSeconds;
            if (reduced) scanner.spans.clear();
            spanFromNextCycle(scanner.spans, std::int64_t(std::floor(cycle)), lamps, std::int64_t(std::ceil(reach)) + 1);
            const ScannerSweep glow{&settings.scannerCurve, settings.scannerSeconds, look.ui.scanner_spread,
                reduced ? 0.0 : look.ui.scanner_decay_seconds, lamps, &scanner.spans, settings.scannerMotion};
            // One lamp crossed is the pulse in place; on the strip's other lamps, the head's edge.
            const unsigned span = reduced ? lamps : glow.span(running);
            const double sweep = sampleCurve(settings.scannerCurve, phase, settings.scannerMotion);
            const double head = reduced ? (lamps - 1) * sweep : glow.head(running);
            const double activity = busy ? 1.0 : (reduced ? 0.0 : std::clamp(1.0 - elapsed / settings.scannerFade, 0.0, 1.0));
            if (outline) {
                const auto steps = static_cast<int16_t>(look.textSteps);
                const auto cell = prUiElement(ui, row, 0, pr::uiStyle(ui, look, BoxRecipe{Part::ScannerSegment, steps}), 0);
                {
                    // The ring below is placed over the cell: the cell is its containing block.
                    auto own = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, cell));
                    auto& group = own.groups[PrLayoutGroup_Box];
                    auto cellBox = prLayoutBoxStyleRecord(tree, group);
                    cellBox.position = PrLayoutPosition_Relative;
                    group = prLayoutBoxStyleIntern(tree, &cellBox);
                    prLayoutTreeFrameSetStyle(tree, cell, prLayoutStyleIntern(tree, &own));
                }
                auto box = prLayoutBoxStyleDefault();
                box.position = PrLayoutPosition_Absolute;
                box.inset[PrRectSide_Left] = box.inset[PrRectSide_Top] = px(0);
                box.width = box.height = prLayoutLengthPercent(100);
                auto hit = prLayoutColorStyleDefault();
                hit.pointerEvents = PrLayoutPointerEvents_None;
                auto record = prLayoutStyleDefault();
                record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
                record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &hit);
                const auto ring = prLayoutTreeFrameReplaced(tree, cell, 0, prLayoutStyleIntern(tree, &record));
                PrLayoutContent content{};
                content.kind = PrLayoutContentKind_Painter;
                content.painter.context = &view;
                content.painter.paint = paintLostOutline;
                content.revision = prHashMixKeys(prHashMixKeys(look.prompt.fill, std::hash<float>{}(k())),
                    std::hash<float>{}(look.prompt.caretRadius));
                prLayoutTreeFrameSetContent(tree, ring, &content);
            }
            // The head and the afterglow it leaves (scanner_glow.h, ui_style scanner_decay_seconds); reduced motion holds
            // the head still and leaves no glow.
            const auto lights = outline || span == 1 || reduced ? std::vector<double>{} : glow.lights(running);
            for (unsigned i = 0; i < (outline ? 0u : lamps); ++i) {
                const double distance = (i - head) / look.ui.scanner_spread; // Gaussian width in lamp spacings
                const double light = span == 1
                    ? (reduced ? 1.0 : pipPulse().light(running)) * std::exp(-0.5 * distance * distance)
                    : lights.empty() ? std::exp(-0.5 * distance * distance) : lights[i];
                const auto steps = static_cast<int16_t>(look.textSteps);
                const auto level = uint8_t(std::lround((nudging ? nudge.light(sinceNudge) : light) * 255));
                // The nudge is the knight rider on every cell it lands on, the stopped (grey) one too: an idle AI's cosmetic
                // nudge (AGENTS.md "Prompts and sending", LOCKED: "nudge sound + knight rider") lights the lamp for
                // its flash and dark, and the grey comes back when they end.
                const auto lit = uint8_t(std::lround((nudging ? 1.0 : activity) * 255));
                const auto peak = uint16_t(std::lround(gain * 64));
                const auto record = pr::uiStyle(ui, look, BoxRecipe{Part::ScannerSegment, steps},
                    ScannerLight{level, steps, peak, lit});
                const auto cell = prUiElement(ui, row, 0, record, 0);
                if (i) {
                    PrKitPlace place{};
                    place.flex = PrKitFlex_Fixed;
                    place.margin.left = (scanner.spread * (cellWidth + settings.scannerGap) - cellWidth) * k();
                    prKitPlace(kit, cell, place);
                }
                // Its glow and rim (lampGlow), which cool with the lamp.
                const auto lamp = scannerLamp(look, level, peak, lit);
                const auto glowed = lampGlow(look, lamp, level, lit, cellWidth * k(), k());
                glowAround(cell, lamp.body, glowed.strength, glowed.reach, glowed.hot ? &glowed.rim : nullptr, level >> 5);
            }
            if (busy && count > lamps) {
                const auto badge = element(row, Part::CaptionBubble);
                {
                    auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, badge));
                    auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
                    box.margin[PrRectSide_Left] = px(settings.scannerGap * k());
                    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
                    prLayoutTreeFrameSetStyle(tree, badge, prLayoutStyleIntern(tree, &record));
                }
                label(badge, "+" + std::to_string(count - lamps), textStyle(PrKitTextRole_Meta, kStatusTone));
            }
        } else if (drawn == CursorLook::Red) {
            // Broken: a steady red cell, with its glow (ui_style cursor_glow_radius, cursor_glow_strength). Out of
            // credits draws no cursor at all: the bubble is the one status (Glenn, 2026-11-30: "No cursor is fine.").
            const auto cell = prUiElement(ui, column, 0, cursorStyle(ui, look, state, 0), 0);
            glowAround(cell, cursorFill(look, state, 0), look.ui.cursor_glow_strength, look.ui.cursor_glow_radius * k());
        }
        if (!bubblesDrawn) personBubbles();
    }

    // While the prompt shows a quote, its area is as tall as its text at the last layout, up to kPromptMaxLines of the
    // prompt's lines: the quote's closer lines (quote_line_pitch) and its gaps (quoteGap) are not whole rows, and the
    // kit's area is a whole number of them (promptRows), which would hide the line typed under the quote or leave part
    // of an empty one. The area's padding and borders are the kit's (oneLineArea).
    void quoteAreaHeight(PrLayoutNode area) {
        if (view.promptShown.quotes.empty() || view.prompt == kPrLayoutNodeNone) return;
        const PrLayoutNode text = prLayoutNodeFirstChild(tree, view.prompt);
        if (text == kPrLayoutNodeNone) return;
        const PrLayoutRect box = prLayoutNodeBounds(tree, text, PrLayoutCoordinates_Layout);
        const float pitch = look.ui.line_pitch * k();
        const float height = std::clamp(prLayoutUnitToPx(box.bottom - box.top), pitch, look.prompt.maxLines * pitch);
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, area));
        auto geometry = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
        geometry.height = px(height + oneLineArea(k(), look.ui.line_pitch) - pitch);
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &geometry);
        prLayoutTreeFrameSetStyle(tree, area, prLayoutStyleIntern(tree, &record));
    }

    // The kit's text area has a fixed number of rows; the prompt grows with its text up to kPromptMaxLines, so the rows
    // come from how tall the text was at the last layout. A workaround for the area's missing auto height. It assumes the
    // area's first child holds its text (kit_input.cpp editedText); Prax has no public auto-height area or query for
    // the area's text element (a request).
    uint32_t promptRows() {
        if (view.prompt == kPrLayoutNodeNone)
            return 1;
        // A prompt of another tree (the window's, as an offscreen shot of the same view finds it) has no rows here yet.
        if (!prLayoutNodeIsValid(tree, view.prompt))
            return view.promptRows;
        PrLayoutNode text = prLayoutNodeFirstChild(tree, view.prompt);
        if (text == kPrLayoutNodeNone)
            return view.promptRows;
        PrLayoutRect box = prLayoutNodeBounds(tree, text, PrLayoutCoordinates_Layout);
        float lines = std::round(prLayoutUnitToPx(box.bottom - box.top) / (look.ui.line_pitch * k()));
        return uint32_t(std::clamp(lines, 1.0f, look.prompt.maxLines));
    }

    PromptCommands::Position commandPosition(const Tab& tab, std::uint64_t session) const {
        const auto inFlight = std::count_if(view.outgoing.begin(), view.outgoing.end(), [&](const auto& bubble) {
            return !bubble.hidden && bubble.tab == tab.id && bubble.session == session;
        });
        return PromptCommands::position(tab, std::size_t(inFlight));
    }

    // Only the prompt's own submit keys go here. A picker may dispatch a generated command through promptKey too.
    void submitPromptKey(std::size_t active, const char* key) {
        const auto& tab = model.tab(active);
        const auto session = view.promptSession(tab);
        if (!session || !view.windowApp.surface.promptCommand) {
            promptKey(active, key);
            return;
        }
        const auto id = tab.id;
        const auto text = tab.draft;
        const auto at = commandPosition(tab, session);
        promptKey(active, key);
        if (model.tab(active).draft != text)
            view.promptCommands.add(id, session, at, text, View::goalSetText(text));
    }

    // The person's stop of the tab's AI (/stop, or /stop all with `all`): the window's stop (FrameHost: that AI's uploads
    // cancelled, then the stop sent), the one path the native guard and the policy's plan both take.
    void runStop(std::size_t active, bool all) {
        const auto& stop = all && view.stopAll ? view.stopAll : view.stop;
        if (model.tab(active).kind == TabKind::AI && stop) {
            model.set_draft(active, {});
            view.problem.clear();
            stop();
        } else {
            view.problem = look.words.stop_needs_ai;
        }
    }

    // /restart: sent to the server, which runs the person's stop of the tab's AI (the same blank slate /stop runs) and
    // starts a fresh driver, saying so in this session (Drivers::restartAI). Never a question, never refused; never the
    // window's restart (that is /restart window).
    void runRestartAI(std::size_t active) {
        if (!view.restartAI) {
            view.problem = "This window has no nexus server to restart an AI's driver on.";
            return;
        }
        model.set_draft(active, {});
        view.problem.clear();
        view.restartAI();
    }

    void promptKey(std::size_t active, const char* key) {
        const Tab& tab = model.tab(active);
        if (!tab.draft.empty() || !tab.held.empty()) view.followEndTab = tab.id;
        std::istringstream words(tab.draft);
        std::string verb;
        words >> verb;
        if (verb == "/secrets") {
            std::string arg, name, extra;
            words >> arg;
            const std::string action = arg.empty() ? "names" : arg == "set" ? "set" : "show";
            if (action == "set") words >> name;
            else name = arg;
            if (words >> extra || (action != "names" && (name.empty() || name.size() > 128 ||
                name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != name.npos ||
                (name.front() >= '0' && name.front() <= '9')))) {
                view.problem = look.words.secrets_usage;
                return;
            }
            if (view.secrets && view.secrets->openVault(action, name)) model.set_draft(active, {});
            else view.problem = look.words.secrets_needs_account;
            return;
        }
        // /stop, /stop all and /restart typed exactly, in an AI's tab: nexus's own, never refused (AGENTS.md
        // "Stopping"; Glenn, 2026-12-11: /stop and /restart "mean what they say"), so acted on natively here, before the
        // client policy is asked anything: rules that answer them with a notice, nothing or a send, or that fail (a
        // bundle the server pushed included), cannot turn them into a prompt for the AI or into nothing.
        if (const NativeCommand native = nativeCommand(tab.draft);
                native != NativeCommand::None && tab.kind == TabKind::AI) {
            if (native == NativeCommand::RestartAI) runRestartAI(active);
            else runStop(active, native == NativeCommand::StopAll);
            return;
        }
        const bool logout = tab.draft == "/logout";
        policy::MessagePlan plan;
        std::string why;
        const std::string aiName(tab.displayName());
        // Whether the AI works, for the keys, is the server's (View::serverCursor), never what a press shows ahead of it.
        const auto& served = view.serverCursor ? view.serverCursor : view.cursor;
        const CursorState now = served ? served(tab.id) : CursorState::None;
        policy::MessageState state{tab.draft, aiName, tab.model, tab.queue.size(),
            now == CursorState::Busy || now == CursorState::Working,
            {}, {}, {}, !view.windowApp.signInAccount.name.empty()};
        if (std::string_view(key) == "Command+Enter" &&
                std::any_of(view.outgoing.begin(), view.outgoing.end(), [&](const auto& bubble) {
                    return !bubble.hidden && view.showsOutgoing(bubble, tab.id);
                })) ++state.queued;
        state.held = !tab.held.empty() || (view.attachments && view.attachments->readyIn(tab.id));
        if (!policy::messagePlan(*view.application, {}, true, key, state, plan, why) ||
                (plan.text && plan.text->size() > kPromptBytes)) {
            view.problem = uiFormat(look.words.prompt_failure, {{"reason", why.empty() ? look.words.prompt_limit : why}});
            return;
        }
        if (plan.nudge && model.tab(active).kind == TabKind::AI) {
            // The nudge, as feedback for an empty Enter while the AI works (window.star prompt_key): a sound of its own
            // that says "hey, look at this!" to the busy AI (sounds.nudge; Glenn, 2026-12-01), and the scanner flashes,
            // its sweep from the left; every press again. Alone it sends nothing; with the take that may follow it,
            // it is the take's one sound (the merged prompt makes no send blip: FrameHost::pollLink).
            if (plan.delivery != policy::Delivery::Release) model.set_draft(active, {});
            view.chirp(view.windowApp.surface.nudgeChirp);
            view.nudgeScanner(model.tab(active).id);
            view.problem.clear();
        }
        if (plan.delivery == policy::Delivery::Help) {
            // The sheet over the whole window (help_sheet.h); the typed /help ran, so it leaves the draft.
            if (openHelp(view)) {
                model.set_draft(active, {});
                if (state.signedOut && view.accountAction) view.accountAction("dismiss");
                view.problem.clear();
            }
            return;
        }
        if (plan.delivery == policy::Delivery::Load) {
            // /load: the Load modal, as Command-L opens it; the typed command ran, so it leaves the draft.
            if (openArchivedSessions(view, model)) {
                model.set_draft(active, {});
                view.problem.clear();
            }
            return;
        }
        if (plan.delivery == policy::Delivery::ClearLocal) {
            model.clear_transcript(active);
            model.set_draft(active, {});
            if (view.clearOpen) view.clearOpen(tab.id);
            if (view.accountAction) view.accountAction("dismiss");
            view.problem.clear();
            return;
        }
        if (plan.delivery == policy::Delivery::SignOut) {
            // With a server, /logout asks first, naming the email (accountDialog); the dialog signs out.
            if (view.logoutTarget) {
                if (openAccountDialog(view, AccountMenuView::Dialog::Logout)) model.set_draft(active, {});
                return;
            }
            if (!view.signOut)
                view.problem = look.words.connect_sign_out;
            else if (view.signOut())
                model.set_draft(active, {});
            return;
        }
        if (logout && (plan.delivery != policy::Delivery::None || plan.text)) {
            // A fork using the older send/queue policy must never turn the command into a message.
            view.problem = look.words.enable_sign_out;
            return;
        }
        if (plan.delivery == policy::Delivery::Restart) {
            model.set_draft(active, {});    // the command itself is no draft to keep
            view.problem.clear();
            if (view.restartClient) view.restartClient();
            else view.problem = look.words.restart_unsupported;
            return;
        }
        if (plan.delivery == policy::Delivery::Stop || plan.delivery == policy::Delivery::StopAll) {
            runStop(active, plan.delivery == policy::Delivery::StopAll);
            return;
        }
        if (plan.delivery == policy::Delivery::TakeQueue) {
            // An empty Enter while the AI works with prompts queued: the server hands the AI every queued prompt as one
            // message (src/sync/hub.cpp takeQueueAction); it decides again, and does nothing if the queue is gone by
            // then. Its sound and flash are the nudge's, above.
            if (model.tab(active).kind == TabKind::AI && view.takeQueue) {
                model.set_draft(active, {});
                view.takeQueue();
                view.problem.clear();
            }
            return;
        }
        if (plan.delivery == policy::Delivery::CloseSession) {
            // The server decides whether the session closes (it refuses one the AI works in, and says why).
            if (model.tab(active).kind == TabKind::AI && view.closeSession) {
                model.set_draft(active, {});
                view.closeSession();
                view.problem.clear();
            } else {
                view.problem = look.words.close_needs_ai;
            }
            return;
        }
        if (plan.delivery == policy::Delivery::NewSession) {
            // /new [name]: Command-N's new session, through the one path (FrameHost newSession), then the name typed
            // after it entered on the new page as /name <name> is, which goes once the server makes the session
            // (sendAfterCreate). Refused (the reason is the line under the prompt), the command stays typed.
            if (model.tab(active).kind != TabKind::AI || !view.newSession || !view.shownSession) return;
            const std::string typed = model.tab(active).draft;
            const auto before = view.shownSession();
            model.set_draft(active, {});
            view.newSession();
            if (view.shownSession() == before) {
                model.set_draft(active, typed);
                return;
            }
            if (plan.text) runTyped(active, "/name " + *plan.text);
            return;
        }
        if (plan.delivery == policy::Delivery::Merge) {
            // /merge: sent to the server, which merges every session of the tab's AI (docs/merge.md); the tab shows the
            // merged session once it is made (FrameHost mergeSessions). Never a question.
            if (model.tab(active).kind != TabKind::AI || !view.mergeSessions) return;
            model.set_draft(active, {});
            view.problem.clear();
            view.mergeSessions("/merge");
            return;
        }
        if (plan.delivery == policy::Delivery::RestartAI) {
            if (model.tab(active).kind == TabKind::AI) runRestartAI(active);
            return;
        }
        if (plan.delivery == policy::Delivery::CloseAll) {
            // /close all: the same path as /merge (docs/merge.md): sent to the server, the tab showing the fresh session.
            if (model.tab(active).kind != TabKind::AI || !view.mergeSessions) return;
            model.set_draft(active, {});
            view.problem.clear();
            view.mergeSessions("/close all");
            return;
        }
        if (plan.delivery == policy::Delivery::OpenTerminal) {
            // /terminal: Command-T's terminal tab (openTerminal), the one path.
            model.set_draft(active, {});
            openTerminal();
            return;
        }
        if (plan.delivery == policy::Delivery::Close) {
            // /close: the session the tab shows closed at once, never asking; on the AI's last, /clear.
            if (model.tab(active).kind != TabKind::AI) {
                view.problem = look.words.close_needs_ai;
                return;
            }
            model.set_draft(active, {});
            view.problem.clear();
            closeShownSession(0, nullptr);
            return;
        }
        if (plan.delivery == policy::Delivery::Quit) {
            model.set_draft(active, {});
            if (view.quit) view.quit();
            else view.problem = look.words.quit_unsupported;
            return;
        }
        if (plan.delivery == policy::Delivery::Quiet || plan.delivery == policy::Delivery::Loud) {
            if (view.setQuiet) view.setQuiet(plan.delivery == policy::Delivery::Quiet);
            model.set_draft(active, {});
            return;
        }
        if (!view.windowApp.surface.items && !logout && !view.windowApp.surface.promptCommand && view.activateSignIn && view.activateSignIn())
            return; // Keep the exact draft, even if the fork rewrites or drops empty prompts.
        if (plan.text)
            model.set_draft(active, std::move(*plan.text));
        if ((plan.delivery == policy::Delivery::Hold || plan.delivery == policy::Delivery::Release) &&
            !tab.draft.empty() && !tab.held.empty() && tab.held.size() + kHeldJoin.size() + tab.draft.size() > kPromptBytes) {
            view.problem = look.words.combined_message_limit;
            return;
        }
        if (plan.delivery == policy::Delivery::Hold) {
            if (model.hold_draft(active)) view.chirp(view.windowApp.surface.holdChirp);
            return;
        }
        if (plan.delivery == policy::Delivery::Release) {
            model.hold_draft(active); // Command+Enter puts the current draft last.
            const auto draft = tab.draft;
            const bool sending = !tab.held.empty() || (view.attachments && view.attachments->readyIn(tab.id));
            // The send blip first, on the press itself, before the send's work (Glenn, 2026-12-02: "it should
            // immediately correspond (as with all sound effects) to the input event" / "play it *first*"); only for a
            // send that goes: a refusal here is local and instant, so it is decided before the sound (sendRefused).
            if (!plan.nudge && sending &&      // a full send's one sound is the nudge, played above
                    !(view.sendRefused && view.sendRefused(active, tab.held)))
                view.chirp(view.windowApp.surface.sendChirp);
            if (sending) {
                model.set_draft(active, tab.held);
                if (view.submit) view.submit(active, true);
                else model.send(active);
                if (tab.draft.empty()) {
                    if (plan.interrupt && view.takeQueue) view.takeQueue();
                    if (look.transcriptStyle.personFlashPeak > 1)
                        view.sentFlashes.push_back({tab.id, tab.transcript.size(), tab.transcriptGeneration, tab.held, view.time});
                    model.pop_held(active);
                }
            }
            model.set_draft(active, draft);
            return;
        }
        if (plan.delivery != policy::Delivery::None) {
            const auto sentAt = tab.transcript.size();
            const auto sent = tab.draft;
            const bool queue = plan.delivery == policy::Delivery::Queue;
            // The send blip first, on the press, never when the server shows the prompt (Glenn, 2026-12-02: "every
            // effect and sound should be triggered *immediately* not after any action that is done..."). `/goal <text>`
            // is a send like any other (its text goes to the AI), so it blips too; no other Nexus command
            // (prompt_command) does, and a "/" line that is no command is a prompt, which does. A send this
            // window refuses (sendRefused: local, instant) makes no sound: the refusal is decided first.
            if ((plan.delivery == policy::Delivery::Send || queue) && model.tab(active).kind == TabKind::AI &&
                    ((!sent.empty() && (!view.windowApp.surface.promptCommand || !View::goalSetText(sent).empty())) ||
                     (!view.windowApp.surface.promptCommand && view.attachments && view.attachments->readyIn(tab.id))) &&
                    !(view.sendRefused && view.sendRefused(active, sent)))
                view.chirp(view.windowApp.surface.sendChirp);
            if (view.submit)
                view.submit(active, queue);
            else if (queue)
                model.queue(active);
            else
                model.send(active);
            if (!queue && !sent.empty() && sent.front() != '/' && tab.draft.empty() &&
                    look.transcriptStyle.personFlashPeak > 1 && !prUiUserPreferences(ui).reducedMotion)
                view.sentFlashes.push_back({tab.id, sentAt, tab.transcriptGeneration, sent, view.time});
        }
        if (!plan.notices.empty()) {
            view.problem.clear();
            for (const auto& notice : plan.notices) {
                if (!view.problem.empty())
                    view.problem += "\n";
                view.problem += notice;
            }
        }
    }

    double promptPulseGain(bool visible, double amplitude) {
        const bool animate = idleAnimation(view.lastInput);
        view.energyAnimating |= visible && animate;
        const double phase = std::fmod(view.time, look.prompt.caretSeconds);
        // Reserve a moving part of the cycle even in profiles with a short period and long holds.
        const double hold = std::min<double>(look.prompt.caretHold, look.prompt.caretSeconds * 0.45);
        const double rise = (look.prompt.caretSeconds - 2 * hold) / (1 + look.prompt.caretFallRatio);
        const double travelEnd = look.prompt.caretSeconds - hold;
        const double ramp = phase < rise ? phase / rise :
            std::clamp((travelEnd - phase) / (travelEnd - rise - hold), 0.0, 1.0);
        const double wave = !animate ? 1 : look.prompt.caretCurve.empty() ?
            motionStep(look.prompt.caretMotion, ramp) : sampleCurve(look.prompt.caretCurve, phase / look.prompt.caretSeconds, look.prompt.caretMotion);
        const double peak = std::clamp(prUiDisplay(ui).headroom, 1.f, look.prompt.caretPeak);
        const double gain = std::round(64 * (look.ui.caret_floor + (peak - look.ui.caret_floor) * (0.5 + amplitude * (wave - 0.5)))) / 64;
        return gain;
    }

    // The one-pip scanner's pulse (scanner_glow.h PipPulse), from the transcript style: its curve, cycle and floor.
    PipPulse pipPulse() const {
        const auto& settings = look.transcriptStyle;
        return PipPulse{&settings.scannerCurve, settings.scannerSeconds, settings.scannerPulseFloor, settings.scannerMotion};
    }

    // The scanner's clock for the tab showing: seconds since its AI began working (View::scanners), the same `running`
    // its strip is drawn at while it works, and running on when it stops. A tab with no scanner yet: the frame's time.
    double scannerClock() const {
        if (model.tab_count() == 0) return view.time;
        const auto found = view.scanners.find(view.scannerKey(model.tab(model.active()).id));
        return found == view.scanners.end() ? view.time
            : view.time - scannerNudge(!idleAnimation(view.lastInput)).origin(found->second.started, found->second.nudged, view.time);
    }

    // The nudge's flash, dark and restart as the profile sets them (transcript_style scanner_nudge_*); with reduced
    // motion, none: the sweep restarts at the nudge.
    ScannerNudge scannerNudge(bool reduced) const {
        const auto& settings = look.transcriptStyle;
        if (reduced) return ScannerNudge{settings.scannerNudgePeak, 0, 0};
        return ScannerNudge{settings.scannerNudgePeak, settings.scannerNudgeSeconds, settings.scannerNudgeDarkSeconds};
    }

    // The prompt caret's lamp this frame (promptCaret): the one source of the caret's orange, its light and its pulse.
    // The goal's outline is drawn in it too (goalOverlay), so the two always match. Reduced motion holds it lit.
    struct PromptLamp {
        ScannerLamp lamp;
        uint8_t level;
    };
    PromptLamp promptLamp() {
        const bool animate = idleAnimation(view.lastInput);
        view.energyAnimating |= animate;
        const double light = animate ? pipPulse().opposite(scannerClock()) : 1.0;
        const auto level = uint8_t(std::lround(light * 255));
        const auto peak = uint16_t(std::lround(std::clamp(prUiDisplay(ui).headroom, 1.0f, look.transcriptStyle.scannerPeak) * 64));
        return {scannerLamp(look, level, peak, 255, look.prompt.caretInk), level};
    }

    PrColor promptPulse(bool visible, double amplitude) {
        return linearGain(rgb(look.prompt.caretInk), promptPulseGain(visible, amplitude));
    }

    void connectingMessage(PrLayoutNode parent) {
        const auto node = label(parent, look.words.connecting_label,
            textStyle(PrKitTextRole_Title, kNoticeTone, PrKitTextAlign_Center));
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
        auto face = prTextFontStyle(font.font);
        face.size = look.ui.connecting_text_size * k();
        if (!view.connectingFont || prTextFontStyle(view.connectingFont.get()).size != face.size ||
            prTextFontStyle(view.connectingFont.get()).weight != face.weight ||
            prTextFontSet(view.connectingFont.get()) != kit->theme.fonts) {
            const PrTextFontDesc desc{.set = kit->theme.fonts, .families = &kit->theme.ui,
                .familyCount = 1, .style = face, .locale = prTextFontLocale(font.font)};
            view.connectingFont.reset(prTextFontCreate(&desc));
        }
        font.font = view.connectingFont.get();
        font.lineHeight = prLayoutLineHeightPx(face.size * look.ui.display_line_height);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &font);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
        ink(node, look.colors.connecting_ink, false, promptPulseGain(true, 1));
    }

    void promptCaret(PrLayoutNode parent, PrLayoutNode edit) {
        auto clearEditCaret = [&] {
            PrLayoutCaret existing{};
            if (prLayoutTreeCarets(tree, &existing, 1) == 1) {
                auto ancestor = existing.position.node;
                while (ancestor != edit && ancestor != kPrLayoutNodeNone)
                    ancestor = prLayoutNodeParent(tree, ancestor);
                if (ancestor == edit) prLayoutTreeFrameSetCarets(tree, nullptr, 0);
            }
        };
        if (promptInactive() || prUiFocus(ui) != edit) {
            clearEditCaret();
            return;
        }
        const auto selection = prUiTextEditSelection(ui, edit);
        PrLayoutCaret caret{};
        if (selection.anchor != selection.caret || prLayoutTreeCarets(tree, &caret, 1) != 1) return;
        auto ancestor = caret.position.node;
        while (ancestor != edit && ancestor != kPrLayoutNodeNone)
            ancestor = prLayoutNodeParent(tree, ancestor);
        if (ancestor != edit) return;

        PrLayoutRect bounds{};
        if (!prLayoutNodeTextCaret(tree, caret.position.node, caret.position.offset, caret.affinity,
                PrLayoutCoordinates_Viewport, &bounds)) return;
        auto at = prLayoutRectToPx(bounds);
        // At the end of a span's hidden closing marker the caret's leaf has no height (hiddenLook: no line height of its
        // own), so its rect sits on the line's baseline and the caret would stand lower than on any other text: the
        // caret takes the line's top and bottom from the last leaf before it that has a height, where that leaf ends.
        if (at.bottom - at.top < 1) {
            PrLayoutNode before = kPrLayoutNodeNone;
            bool reached = false;
            textNodes(tree, edit, [&](PrLayoutNode leaf) {
                reached |= leaf == caret.position.node;
                if (reached) return;
                PrLayoutRect end{};
                if (prLayoutNodeTextCaret(tree, leaf, uint32_t(prLayoutNodeText(tree, leaf).size), PrLayoutTextAffinity_Downstream,
                        PrLayoutCoordinates_Viewport, &end) && prLayoutRectToPx(end).bottom - prLayoutRectToPx(end).top >= 1)
                    before = leaf;
            });
            PrLayoutRect end{};
            if (before != kPrLayoutNodeNone && prLayoutNodeTextCaret(tree, before, uint32_t(prLayoutNodeText(tree, before).size),
                    PrLayoutTextAffinity_Downstream, PrLayoutCoordinates_Viewport, &end)) {
                at.top = prLayoutRectToPx(end).top;
                at.bottom = prLayoutRectToPx(end).bottom;
            }
        }
        const auto field = prLayoutRectToPx(prLayoutNodeBounds(tree, edit, PrLayoutCoordinates_Viewport));
        const auto origin = prLayoutRectToPx(prLayoutNodeBounds(tree, parent, PrLayoutCoordinates_Viewport));
        prLayoutTreeFrameSetCarets(tree, nullptr, 0);
        const auto [width, height] = look.prompt.segmentSize(k());
        const float top = (at.top + at.bottom - height) / 2;
        if (at.left < field.left || at.left > field.right || at.bottom <= field.top || at.top >= field.bottom ||
                height > field.bottom - field.top) return;

        auto box = prLayoutBoxStyleDefault();
        box.position = PrLayoutPosition_Absolute;
        box.height = px(height);
        const std::string& draft = view.promptShown.text;     // what the prompt shows, its quotes rendered
        const bool afterText = !draft.empty() && selection.caret == draft.size() && draft.back() != '\n';
        const bool inserting = selection.caret < draft.size();
        const float ratio = std::max(1.f, prUiDisplay(ui).pixelRatio);
        const float thin = std::round(std::max(look.ui.insertion_caret_min_width, look.ui.insertion_caret_width * k()) * ratio) / ratio;
        const float drawnWidth = inserting ? std::min(width, thin) : width;
        box.width = px(drawnWidth);
        const float left = inserting ? std::round((at.left - drawnWidth / 2) * ratio) / ratio :
            at.left + (afterText ? look.prompt.caretGap * k() : 0);
        box.inset[PrRectSide_Left] = px(std::clamp(left, field.left,
            std::max(field.left, field.right - drawnWidth)) - origin.left - look.ui.prompt_border_width);
        const float alignedTop = std::clamp(top + look.prompt.caretOffsetY * k(), field.top, field.bottom - height);
        box.inset[PrRectSide_Top] = px(alignedTop - origin.top - 1);
        // A one-pip scanner lamp in the caret's orange (Glenn, 2026-11-30: "make the prompt orange equivalent to a one
        // pip knight rider bar (but have it out of phase, thanks!)"): the scanner's lamp (scannerLamp, lampGlow), its
        // light the one-pip pulse half a cycle from the blue pip's on the same clock (PipPulse::opposite,
        // scannerClock), at the scanner's peak; reduced motion holds it lit, as it holds the blue pip (promptLamp).
        const auto [lamp, level] = promptLamp();
        const auto glowed = lampGlow(look, lamp, level, 255, drawnWidth, k());
        auto decoration = prLayoutDecorationStyleDefault();
        decoration.background = prColor16FromColor(lamp.core);
        radius(decoration, look.prompt.caretRadius * k());
        PrLayoutShadow shadows[3]{};
        uint32_t shadowCount = glowShadows(shadows, lamp.body, glowed.strength, glowed.reach);
        if (glowed.hot) shadows[shadowCount++] = glowed.rim;
        decoration.shadows = prLayoutShadowIntern(tree, shadows, shadowCount);
        auto hit = prLayoutColorStyleDefault();
        hit.pointerEvents = PrLayoutPointerEvents_None;
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &hit);
        prLayoutTreeFrameElement(tree, parent, 0, prLayoutStyleIntern(tree, &record));
    }

    // The text leaves of the prompt's edit in order, each with where its text starts in all of it (a prompt with a quote
    // has a leaf for each style run, promptStyledBuffer), and all their text as one.
    struct PromptLeaves {
        struct Part { PrLayoutNode node; uint32_t base; uint32_t size; };
        std::vector<Part> parts;
        std::string text;
        bool empty() const { return parts.empty(); }
    };

    PromptLeaves promptLeaves(PrLayoutNode edit) {
        PromptLeaves leaves;
        textNodes(tree, edit, [&](PrLayoutNode node) {
            const auto text = prLayoutNodeText(tree, node);
            leaves.parts.push_back({node, uint32_t(leaves.text.size()), uint32_t(text.size)});
            leaves.text.append(text.data, text.size);
        });
        return leaves;
    }

    // The prompt's styles (its PrKitTextAreaStyle table, by PrTextEditStyle): its own text, a quote's lines, and the
    // faces of the person's Markdown as the bubble draws them (Glenn, 2026-12-01: "the idea is that markdown renders as
    // it's typed").
    enum PromptStyle : PrTextEditStyle {
        kPromptText, kPromptQuote, kPromptEmphasis, kPromptStrong, kPromptStrongEmphasis, kPromptCode, kPromptHidden,
        kPromptStyles
    };
    static PrTextEditStyle promptStyleOf(const ChatSourceRun& run) {
        if (run.inlineCode) return kPromptCode;
        if (run.role == PrKitTextRole_BodyItalic) return kPromptEmphasis;
        if (run.role == PrKitTextRole_Strong) return run.emphasized ? kPromptStrongEmphasis : kPromptStrong;
        return kPromptText;
    }

    // While the prompt holds a quote or Markdown that sets a face, its text lives in a buffer of the view's own whose
    // style runs mark each quote's lines (kPromptQuote, the regular weight, so the quote takes the weight quoteLook gives
    // it) and each run of emphasis, strong text and inline code by the bubble's parse (chatSourceRuns), a quote's
    // lines over any Markdown in them. Their markers stay characters of the text, hidden (kPromptHidden) or, while
    // the person edits there, dimmed by promptMarkdown, so the caret and the selection step over every character
    // sent. The buffer follows what shows (a change of the shown
    // text replaces it); with none of them there is none, and the area edits the value. While an input method composes,
    // the form and the runs stay as they are: its marked text is in the edit, not yet in what shows.
    // The style runs the prompt's buffer holds for `text` as it shows (PromptStyle, starts in order, the first at 0),
    // or none when nothing in it takes a face or a quote's style.
    // The prompt's Markdown as the bubble parses it (chatSourceRuns) and its inline spans (chatInlineSpans), parsed
    // again only when the text changes: a caret move or a selection reads what is kept (View::promptParses counts).
    void promptParse(std::string_view text) {
        if (text == view.promptMarkdownText && view.promptParsed) return;
        view.promptMarkdownText = text;
        view.promptRuns = chatSourceRuns(text, true);
        view.promptSpans = chatInlineSpans(view.promptRuns, text);
        view.promptParsed = true;
        ++view.promptParses;
    }

    static constexpr size_t kPromptStyledSpans = 64;
    std::vector<PrTextEditStyleRun> promptStyleRuns(std::string_view text) {
        const auto& shown = view.promptShown;
        const bool quotes = !shown.quotes.empty() && shown.text == text;
        bool faces = false;
        if (look.transcriptStyle.markdown) {
            promptParse(text);
            faces = !view.promptSpans.empty();
        }
        if (!quotes && !faces) return {};
        std::vector<PrTextEditStyle> at(text.size(), kPromptText);
        view.promptStyledTo = 0;
        if (faces) {
            // The first kPromptStyledSpans spans take their faces; any after them show as typed, their markers dimmed
            // and code on its fill (promptMarkdown), as before this rendering. Each face is a text leaf of its own,
            // and the edit's line lookups walk every leaf, so a frame's cost grows with the square of their number:
            // measured (`--prompt-markdown-cost`), 75 spans cost 0.6 ms a frame and 1.3 ms a caret move, 1,500 spans
            // (a 32 KiB draft full of them) 310 ms and 940 ms; bounded, that draft costs 7.7 ms and 24 ms (6.9 ms and
            // 5.7 ms with no faces at all, the highlights' share). A message has a handful.
            const auto spans = std::min(view.promptSpans.size(), kPromptStyledSpans);
            if (spans) view.promptStyledTo = view.promptSpans[spans - 1].to;
            for (const auto& run : view.promptRuns) {
                if (run.start >= view.promptStyledTo) break;
                std::fill(at.begin() + std::ptrdiff_t(std::min(run.start, at.size())),
                          at.begin() + std::ptrdiff_t(std::min(run.end, at.size())), promptStyleOf(run));
            }
            // A span's markers are out of sight unless the person is editing there (Glenn, 2026-12-01: "I thought you
            // would just remove or hide the extra characters and just render the markdown" and "yes, the markers
            // coming back when I edited there is what I had in mind"): while the prompt has the focus and its caret
            // is in the span or on either edge of it, or a selection overlaps it, they show, dimmed (promptMarkdown).
            // The edge the caret stands on because the person just typed the closing marker is the exception: the
            // span renders as the marker completes it, until the caret moves.
            const bool focused = !promptInactive() && view.prompt != kPrLayoutNodeNone && prUiFocus(ui) == view.prompt;
            const auto selection = focused ? prUiTextEditSelection(ui, view.prompt) : PrUiTextSelection{};
            const size_t from = std::min(selection.anchor, selection.caret), to = std::max(selection.anchor, selection.caret);
            for (size_t s = 0; s < spans; ++s) {
                const auto& span = view.promptSpans[s];
                bool editing = false;
                if (focused) {
                    if (from != to) editing = from < span.to && to > span.from;
                    else editing = selection.caret >= span.from && selection.caret <= span.to &&
                        !(view.promptSettled && *view.promptSettled == selection.caret &&
                          (selection.caret == span.from || selection.caret == span.to));
                }
                if (editing) continue;
                for (const auto& [markFrom, markTo] : span.markers)
                    std::fill(at.begin() + std::ptrdiff_t(std::min(markFrom, at.size())),
                              at.begin() + std::ptrdiff_t(std::min(markTo, at.size())), PrTextEditStyle(kPromptHidden));
            }
        }
        if (quotes)
            for (const auto& q : shown.quotes)
                if (q.lineTo > q.lineFrom)
                    std::fill(at.begin() + std::ptrdiff_t(std::min(q.lineFrom, at.size())),
                              at.begin() + std::ptrdiff_t(std::min(q.lineTo, at.size())), PrTextEditStyle(kPromptQuote));
        std::vector<PrTextEditStyleRun> want;
        for (size_t i = 0; i < at.size(); ++i)
            if (i == 0 || at[i] != at[i - 1]) want.push_back({uint32_t(i), at[i]});
        if (want.size() == 1 && want[0].style == kPromptText) want.clear();
        // A quote alone still takes the buffer (its lines' style), as it always did.
        if (want.empty() && quotes) want.push_back({0, kPromptText});
        return want;
    }

    // The runs the prompt's buffer holds now, none with no buffer.
    std::vector<PrTextEditStyleRun> promptHeldRuns() const {
        if (!view.promptBuffer) return {};
        const auto* have = prTextEditBufferStyleRuns(view.promptBuffer.get());
        return {have, have + prTextEditBufferStyleRunCount(view.promptBuffer.get())};
    }
    static bool sameRuns(const std::vector<PrTextEditStyleRun>& a, const std::vector<PrTextEditStyleRun>& b) {
        return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const PrTextEditStyleRun& x, const PrTextEditStyleRun& y) {
            return x.start == y.start && x.style == y.style;
        });
    }

    void promptStyledBuffer(PrKitTextArea& area) {
        const std::string_view text(area.text.data, area.text.size);
        if (view.prompt != kPrLayoutNodeNone && prUiTextEditIsComposing(ui, view.prompt)) {
            if (view.promptBuffer) area.buffer = view.promptBuffer.get();
            return;
        }
        auto want = promptStyleRuns(text);
        if (want.empty()) {
            view.promptBuffer.reset();
            return;
        }
        if (want.size() == 1 && want[0].style == kPromptText) want.clear();
        if (!view.promptBuffer) {
            view.promptBuffer.reset(prTextEditBufferCreate(area.text));
            view.promptBufferMade = view.time;
        }
        auto* buffer = view.promptBuffer.get();
        const auto held = prTextEditBufferText(buffer);
        if (std::string_view(held.data, held.size) != text) prTextEditBufferSetText(buffer, area.text);
        if (!sameRuns(promptHeldRuns(), want)) {
            prTextEditBufferSetStyle(buffer, 0, prTextEditBufferSize(buffer), 0);
            for (size_t i = 0; i < want.size(); ++i)
                if (want[i].style != 0)
                    prTextEditBufferSetStyle(buffer, want[i].start,
                        i + 1 < want.size() ? want[i + 1].start : prTextEditBufferSize(buffer), want[i].style);
            prUiRequestFrame(ui);
        }
        area.buffer = buffer;
    }

    // A round whose text, caret or selection asks for other style runs than the buffer holds (a paste, a key no other
    // round follows, a caret moving into or out of a span, which shows or hides its markers): one more round in this
    // frame, so that no frame shows the text in the faces or with the markers it had before.
    // The frame runs another round when a node read this round lays out at another extent (prUiExtent): a point of
    // a fresh key, in no flow and drawing nothing, is read before its first layout.
    void promptRestyleRound(PrLayoutNode box, std::string_view text) {
        auto want = promptStyleRuns(text);
        if (want.size() == 1 && want[0].style == kPromptText && view.promptBuffer) want.clear();
        if (sameRuns(want, promptHeldRuns()) && (want.empty() == !view.promptBuffer)) return;
        promptAnotherRound(box);
    }

    // One more round in this frame, whatever the layout: a point of a fresh key in `box`, read before its first layout.
    void promptAnotherRound(PrLayoutNode box) {
        auto place = prLayoutBoxStyleDefault();
        place.position = PrLayoutPosition_Absolute;
        place.width = px(1);
        place.height = px(1);
        auto hit = prLayoutColorStyleDefault();
        hit.pointerEvents = PrLayoutPointerEvents_None;
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &place);
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &hit);
        const auto point = prLayoutTreeFrameElement(tree, box, prHashString(sv("prompt-restyle"), ++view.promptRestyles),
                                                    prLayoutStyleIntern(tree, &record));
        PrVec2 extent{};
        (void)prUiExtent(ui, point, PrUiAxisFlag_Both, &extent);
    }

    // Each quote in the prompt rendered as a quote (prompt_quotes.h; Glenn, 2026-11-30): a bar down its left, in the
    // prompt's left padding so the text keeps the one left edge, as tall as its lines as they wrap, in the bar ink and
    // width every quote in the transcript has too (quoteLook); its text is muted by promptMarkdown. Read off the last layout,
    // as the caret is; a bar past the area's scrolled edges is cut to them.
    void promptQuoteBars(PrLayoutNode parent, PrLayoutNode edit) {
        const auto& shown = view.promptShown;
        if (shown.quotes.empty()) return;
        const auto leaves = promptLeaves(edit);
        if (leaves.empty() || !showsPrompt(leaves.text, shown.text)) return;
        // The leaf a shown offset is in, and its offset there.
        const auto leafAt = [&](size_t offset) -> const PromptLeaves::Part& {
            for (const auto& part : leaves.parts)
                if (offset < part.base + part.size) return part;
            return leaves.parts.back();
        };
        const auto coords = PrLayoutCoordinates_Viewport;
        const auto field = prLayoutRectToPx(prLayoutNodeBounds(tree, edit, coords));
        const auto origin = prLayoutRectToPx(prLayoutNodeBounds(tree, parent, coords));
        if (field.right - field.left < 2 || field.bottom - field.top < 2) return;
        const auto q = quoteLook();
        const float width = q.barWidth;
        // On the field's left edge, the caret's, and nothing in the padding to the left of it (Glenn, 2026-11-30:
        // "align the line left with left edge of cursor").
        const float left = field.left - origin.left - look.ui.prompt_border_width;
        const auto ink = q.bar;
        uint64_t index = 0;
        for (const auto& quote : shown.quotes) {
            ++index;
            PrLayoutRect boxes[64]{};
            const auto& part = leafAt(quote.lineFrom);
            const auto leaf = part.node;
            const auto from = uint32_t(quote.lineFrom) - part.base, to = uint32_t(std::min<size_t>(quote.lineTo, part.base + part.size)) - part.base;
            uint32_t count = quote.lineTo > quote.lineFrom ?
                prLayoutNodeTextRangeBoxes(tree, leaf, from, to, coords, boxes, 64) : 0;
            if (count == 0 && !prLayoutNodeTextCaret(tree, leaf, from, PrLayoutTextAffinity_Downstream,
                                                     coords, &boxes[0])) continue;
            count = std::clamp<uint32_t>(count, 1, 64);
            float top = prLayoutRectToPx(boxes[0]).top, bottom = prLayoutRectToPx(boxes[0]).bottom;
            for (uint32_t i = 1; i < count; ++i) {
                top = std::min(top, prLayoutRectToPx(boxes[i]).top);
                bottom = std::max(bottom, prLayoutRectToPx(boxes[i]).bottom);
            }
            top = std::max(top, field.top);
            bottom = std::min(bottom, field.bottom);
            if (bottom - top < 1) continue;
            auto box = prLayoutBoxStyleDefault();
            box.position = PrLayoutPosition_Absolute;
            box.width = px(width);
            box.height = px(bottom - top);
            box.inset[PrRectSide_Left] = px(left);
            box.inset[PrRectSide_Top] = px(top - origin.top - look.ui.prompt_border_width);
            auto decoration = prLayoutDecorationStyleDefault();
            decoration.background = ink;
            radius(decoration, q.barRadius);
            auto hit = prLayoutColorStyleDefault();
            hit.pointerEvents = PrLayoutPointerEvents_None;
            auto record = prLayoutStyleDefault();
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
            record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &hit);
            const auto bar = prLayoutTreeFrameElement(tree, parent, prHashString(sv("prompt-quote-bar"), index),
                                                      prLayoutStyleIntern(tree, &record));
            view.promptQuoteBars.push_back(bar);
        }
    }

    // The prompt's Markdown as the person's bubble will read it once it is sent: the bubble's parse (parseChatMarkdown,
    // placed in the text by chatSourceRuns) and the bubble's inks. Its links show in the link ink
    // (transcript_style.link_ink) with their source in sight, its inline code in the code ink, and the markers of a span
    // being edited (the caret in it or on its edge, or a selection over it) dimmed; every other span's markers are
    // hidden by its style run (promptStyleRuns), and stay characters of the text sent. A marker that does not pair yet
    // is text, and stays as it is. Here only highlights: their colors change no layout, and the text, the caret, the
    // selection and an input method's composition stay the edit's. The faces (emphasis's italic, strong, inline code's
    // monospace on the code fill, a hidden marker) are the style runs of the prompt's own buffer (promptStyledBuffer);
    // while an input method composes before the buffer is made, inline code takes the code fill here. Headings, lists,
    // code blocks, rules and tables are not drawn in the prompt: their markers show dimmed. A press in the prompt
    // places the caret, so a link there opens nothing. The text is parsed again only when it changes (promptParse).
    void promptMarkdown(PrLayoutNode edit, PrColor selectionFill) {
        const auto& style = look.transcriptStyle;
        if (model.tab(model.active()).draft.empty()) return;
        const auto leaves = promptLeaves(edit);
        if (leaves.empty()) return;
        const auto& allText = leaves.text;
        const std::string_view shown(allText);
        // The quotes as the prompt shows them (prompt_quotes.h), while the area shows the draft's text as it is made
        // (an input method's marked text in it moves the offsets: then the quotes keep the prompt's ink a moment).
        const auto& quoted = view.promptShown;
        const bool quotes = showsPrompt(shown, quoted.text) && !quoted.quotes.empty();
        if (!style.markdown && !quotes) return;
        if (style.markdown) promptParse(shown);
        std::vector<PrLayoutHighlight> highlights;
        const auto add = [&](size_t start, size_t end, PrColor16 color, PrColor16 background = {}) {
            PrLayoutHighlight h{};
            h.start = uint32_t(start);
            h.end = uint32_t(end);
            h.color = color;
            h.background = background;
            highlights.push_back(h);
        };
        const auto markup = prColor16FromColor(faded(rgb(look.prompt.ink), look.ui.prompt_markup_opacity));
        const auto markupBetween = [&](size_t from, size_t to) {
            for (size_t i = from; i < to && i < shown.size(); ++i) {
                if (shown[i] == ' ' || shown[i] == '\n' || shown[i] == '\t') continue;
                size_t j = i;
                while (j < to && j < shown.size() && shown[j] != ' ' && shown[j] != '\n' && shown[j] != '\t') ++j;
                add(i, j, markup);
                i = j;
            }
        };
        size_t at = 0;
        const auto link = prColor16FromColor(rgb(style.linkInk.value_or(look.tabs.selectedFill)));
        if (style.markdown) {
            for (const auto& run : view.promptRuns) {
                markupBetween(at, run.start);
                at = std::max(at, run.end);
                if (!run.href.empty()) add(run.start, run.end, link);
                else if (run.inlineCode)
                    add(run.start, run.end, style.codeInk ? prColor16FromColor(rgb(*style.codeInk)) : PrColor16{},
                        style.codeBackground && (!view.promptBuffer || run.start >= view.promptStyledTo) ?prColor16FromColor(rgb(style.codeFill)) : PrColor16{});
            }
            markupBetween(at, shown.size());
        }
        // A quote's text in the muted ink, the markup's, and nothing else over it: it is the quoted text, not the
        // person's Markdown.
        if (quotes) {
            std::erase_if(highlights, [&](const PrLayoutHighlight& h) {
                return std::any_of(quoted.quotes.begin(), quoted.quotes.end(), [&](const PromptQuote& q) {
                    return h.start < q.shownTo && h.end > q.shownFrom;
                });
            });
            for (const auto& q : quoted.quotes)
                if (q.lineTo > q.lineFrom) add(q.lineFrom, q.lineTo, quoteLook().text);
        }
        if (highlights.empty()) return;
        // Setting the leaf's highlights replaces the selection the edit set on it this round (pr/ui_text_edit.h), so
        // it is set again over them, as the edit sets it: while the area has focus and the selection is not empty.
        // It is not read back from the leaf, which until the frame's commit still holds a selection the edit has
        // since dropped.
        if (!promptInactive() && prUiFocus(ui) == edit) {
            const auto selection = prUiTextEditSelection(ui, edit);
            if (selection.anchor != selection.caret)
                add(std::min(selection.anchor, selection.caret), std::max(selection.anchor, selection.caret), PrColor16{},
                    prColor16FromColor(selectionFill));
        }
        // Each leaf gets the part of the highlights that lies in its text, in its own offsets.
        for (const auto& part : leaves.parts) {
            // A leaf of the last layout that this round has not declared (the runs changed) waits for the next round.
            if (prLayoutTreeFrameOrder(tree, part.node) == kPrLayoutFrameNotCreated) continue;
            std::vector<PrLayoutHighlight> mine;
            for (auto h : highlights) {
                const auto from = std::max<uint32_t>(h.start, part.base), to = std::min<uint32_t>(h.end, part.base + part.size);
                if (from >= to) continue;
                h.start = from - part.base;
                h.end = to - part.base;
                mine.push_back(h);
            }
            prLayoutTreeFrameSetHighlights(tree, part.node, mine.data(), uint32_t(mine.size()));
        }
    }

    // The active goal (Glenn, 2026-12-02: "It should be a visual outline, of ONLY THE GOAL TEXT", "nothing but the text
    // of the goal!!!!", "put the goal TOP center", "inside the output window.", "give it spacing if we're close to the
    // line", "bold.", "white.", "outline is the glowing prompt color. (orange)." and "it can be at most 1/3rd of the
    // display."): the goal's text alone, bold in goal_ink, inside an outline of the prompt caret's lamp (promptLamp: its
    // orange, pulse, glow and HDR) that hugs the text at goal_padding, on goal_fill (the panel's fill when unset), centred
    // across the output area (the transcript's scroller) and footer_padding below its top edge, the distance the panel
    // keeps from the line under the tabs. It is fixed over the area: it takes no layout space, the transcript scrolls
    // under it and it is drawn after it; it takes no pointer, so what is under it still scrolls and selects. At most
    // goal_max_width_fraction of the area wide (the text wraps inside) and goal_max_height_fraction of it high (past that
    // the last line that fits ends with "…"; `/goal` still answers the whole text). It shows while the server's state
    // holds a goal for the tab's session (View::goal), in hide mode too, and only in that tab.
    void goalOverlay() {
        if (view.transcript == kPrLayoutNodeNone || !view.goal || !model.tab_count() ||
                model.tab(model.active()).kind != TabKind::AI) return;
        const auto goal = view.goal(model.tab(model.active()).id);
        if (goal.empty()) return;
        // The area's extent at the last layout: reading it runs the frame another round when it changes, so the goal
        // follows the area within the frame. Before the area's first layout there is none, and the next round has it.
        PrVec2 extent{};
        if (!prUiExtent(ui, view.transcript, PrUiAxisFlag_Both, &extent) || extent.x <= 0 || extent.y <= 0) return;
        const auto area = prLayoutRectToPx(prLayoutNodeBounds(tree, view.transcript, PrLayoutCoordinates_Viewport));
        const auto& s = look.transcriptStyle;
        const float scale = k();
        const float edge = s.goalOutlineWidth * scale, pad = s.goalPadding * scale;
        const float maxWidth = extent.x * s.goalMaxWidthFraction, maxHeight = extent.y * s.goalMaxHeightFraction;
        const float size = kit->theme.types[PrKitTextRole_Body].size;
        const float lineHeight = kit->theme.types[PrKitTextRole_Body].lineHeight;
        PrTextFont* font = helpFont(size, look.ui.bold_weight);
        const float textWidth = std::max(1.f, maxWidth - 2 * (edge + pad));
        const int lines = std::max(1, int(std::floor((maxHeight - 2 * (edge + pad)) / lineHeight)));
        float widest = textWidth;
        const std::string shown = goalFitted(goal, font, textWidth, lines, lineHeight, widest);

        const auto styled = [&](const PrLayoutBoxStyle& box, const PrLayoutFlexStyle& flex,
                                const PrLayoutDecorationStyle& decoration, bool hit) {
            auto record = prLayoutStyleDefault();
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(tree, &flex);
            record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
            if (!hit) {
                auto colors = prLayoutColorStyleDefault();
                colors.pointerEvents = PrLayoutPointerEvents_None;
                record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &colors);
            }
            if (box.zIndexed) {
                // Over the transcript's bubbles (level 1), at the popups' level (2), and declared before them, so a popup, the
                // Disconnected card and the help sheet (100) still stand over it.
                auto effect = prLayoutEffectStyleDefault();
                effect.zIndex = 2;
                record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(tree, &effect);
            }
            return prLayoutStyleIntern(tree, &record);
        };
        // The layer: the area's width, fixed at its top, centring the goal across it.
        auto box = prLayoutBoxStyleDefault();
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.display = PrLayoutDisplay_Flex;
        box.position = PrLayoutPosition_Fixed;
        box.zIndexed = 1;
        box.inset[PrRectSide_Left] = px(area.left);
        // The panel's top at rest is footer_padding under the line; overflowing, it meets the line (transcript, flushTop).
        // The goal keeps one place whichever: footer_padding under the panel's top at rest, so it never jumps as the
        // transcript grows past the area.
        const float rest = transcriptFlush_ ? area.top + look.ui.output_border_width + look.ui.footer_padding * scale : area.top;
        box.inset[PrRectSide_Top] = px(rest + look.ui.footer_padding * scale);
        box.inset[PrRectSide_Right] = box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
        box.width = px(extent.x);
        auto flex = prLayoutFlexStyleDefault();
        flex.direction = PrLayoutFlexDirection_Row;
        flex.justifyContent = PrLayoutAlignment_Center;
        flex.alignItems = PrLayoutAlignment_FlexStart;
        const PrLayoutNode parent = popupParent_ != kPrLayoutNodeNone ? popupParent_ : prLayoutTreeRoot(tree);
        const auto layer = prUiElement(ui, parent, prHashString(sv("active-goal"), 0),
            styled(box, flex, prLayoutDecorationStyleDefault(), false), 0);
        // The outline round the text, in the caret's lamp and glow.
        const auto [lamp, level] = promptLamp();
        const auto glowed = lampGlow(look, lamp, level, 255, edge, scale);
        box = prLayoutBoxStyleDefault();
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.display = PrLayoutDisplay_Block;
        box.minWidth = px(0);
        // As wide as its widest line, so the outline hugs the text even where it wraps (a wrapped block alone would take
        // the whole width it may have); a pixel to spare, so the line the measure fitted fits the layout too.
        box.width = px(std::min(maxWidth, std::ceil(widest) + 1 + 2 * (edge + pad)));
        box.maxWidth = px(maxWidth);
        box.maxHeight = px(maxHeight);
        box.overflowX = box.overflowY = PrLayoutOverflow_Hidden;
        padding(box, pad, pad, pad, pad);
        auto decoration = prLayoutDecorationStyleDefault();
        decoration.background = prColor16FromColor(rgb(s.goalFill.value_or(
            s.conversationPanel ? s.panelFill.value_or(look.tabs.fill) : look.colors.background)));
        for (int side = 0; side < PrRectSide_Count; ++side) {
            box.border[side] = prLayoutUnitFromPx(edge);
            decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
            decoration.borderColor[side] = prColor16FromColor(lamp.body);
        }
        radius(decoration, look.prompt.radius * scale);
        PrLayoutShadow shadows[2]{};
        decoration.shadows = prLayoutShadowIntern(tree, shadows, glowShadows(shadows, lamp.body, glowed.strength, glowed.reach));
        flex = prLayoutFlexStyleDefault();
        flex.shrink = 1;
        view.goalBox = prUiElement(ui, layer, 0, styled(box, flex, decoration, false), 0);
        // The text: bold, goal_ink, the prompt's size and line height, centred line by line.
        auto appearance = textStyle(PrKitTextRole_Body, kChatTone, PrKitTextAlign_Center);
        appearance.wrap = PrKitWrap_Wrap;
        const auto text = label(view.goalBox, shown, appearance);
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, text));
        auto face = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
        face.font = font;
        face.letterSpacing = 0;
        face.lineHeight = prLayoutLineHeightPx(lineHeight);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &face);
        auto colors = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
        colors.color = prColor16FromColor(rgb(s.goalInk));
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &colors);
        prLayoutTreeFrameSetStyle(tree, text, prLayoutStyleIntern(tree, &record));
    }

    // `goal` as the goal's box shows it: whole when it wraps to at most `lines` lines `width` px wide in `font`, else the
    // longest start of it that, ended with "…", does. `widest` is the advance of its widest line.
    std::string goalFitted(const std::string& goal, PrTextFont* font, float width, int lines, float lineHeight,
                           float& widest) {
        if (!view.windowShaper && !fallbackTabShaper)
            fallbackTabShaper.reset(prTextShaperCreate(PrTextShaperBackend_Default));
        auto* shaper = view.windowShaper ? view.windowShaper : fallbackTabShaper.get();
        if (!shaper || !font) return goal;
        if (!tabLayout) tabLayout.reset(prTextLayoutCreate());
        const auto fits = [&](std::string_view text) {
            const PrTextLayoutDesc desc{.text = sv(text), .font = font, .shaper = shaper, .width = width,
                .lineHeight = lineHeight};
            prTextLayoutSet(tabLayout.get(), &desc);
            return prTextLayoutLineCount(tabLayout.get()) <= uint32_t(lines);
        };
        const auto measured = [&](std::string shown) {
            fits(shown);
            widest = 0;
            for (uint32_t i = 0; i < prTextLayoutLineCount(tabLayout.get()); ++i)
                widest = std::max(widest, prTextLayoutLine(tabLayout.get(), i).width);
            return shown;
        };
        if (fits(goal)) return measured(goal);
        const auto cut = [&](size_t at) {
            std::string out = goal.substr(0, at);
            while (!out.empty() && (out.back() == ' ' || out.back() == '\n' || out.back() == '\t')) out.pop_back();
            return out + "…";
        };
        std::vector<size_t> starts;     // where each character after the first begins
        for (size_t i = 1; i < goal.size(); ++i)
            if ((static_cast<unsigned char>(goal[i]) & 0xC0) != 0x80) starts.push_back(i);
        size_t lo = 0, hi = starts.size();     // the answer is in starts[lo, hi), or none fits
        while (lo < hi) {
            const size_t mid = lo + (hi - lo) / 2;
            if (fits(cut(starts[mid]))) lo = mid + 1; else hi = mid;
        }
        return measured(lo == 0 ? std::string("…") : cut(starts[lo - 1]));
    }

    // `composing`: an input method was composing in the prompt before this round's events (read in build).
    void prompt(PrLayoutNode footer, bool composing) {
        const auto active = model.active();
        // The prompt's rounded box, holding the plus and the text area: the kit has no rounded text area and no slot
        // for an icon inside one (frameless). Enter sends and Command-Enter queues, captured on the box, so the area
        // never sees them; every other Enter (Shift-Enter among them) goes to the area, which breaks the line (pr/ui.h).
        attachmentStrip(footer, model.tab(active).id);
        // The prompt's dictation says only what went wrong (a refused microphone, a recognizer that stopped), above it.
        if (view.voice && view.voice->trouble && !view.phoneMenu && view.windowApp.surface.voiceMic) {
            auto why = textStyle(PrKitTextRole_BodySmall, kNoticeTone, PrKitTextAlign_Center);
            why.wrap = PrKitWrap_Wrap;
            caption(footer, view.voice->line, why);
        }
        PrLayoutNode box = element(footer, Part::Prompt, 0, prHashString(sv("prompt-box"), 0));
        view.promptBox = box;
        // The remove key with the caret at the prompt's start and nothing selected removes the last attachment; it is
        // captured only then, so everywhere else the key edits the text as it always does.
        const bool inactive = promptInactive();
        if (!inactive && view.attachments && view.removeAttachment && view.prompt != kPrLayoutNodeNone &&
                prUiFocus(ui) == view.prompt) {
            const auto list = view.attachments->of(model.tab(active).id);
            const auto at = prUiTextEditSelection(ui, view.prompt);
            if (!list.empty() && at.anchor == 0 && at.caret == 0 && uiKey(box, view.windowApp.surface.keys.remove_attachment))
                view.removeAttachment(list.back()->id);
        }
        // Each is one press: a held key's repeats are captured and dropped, so holding Enter sends, takes the queue or
        // nudges once (Glenn, 2026-12-02: "it should correspond to a press, not a hold of enter").
        bool send = !inactive && uiKey(box, view.windowApp.surface.keys.submit);
        bool queue = !inactive && uiKey(box, view.windowApp.surface.keys.queue);
        const bool forceSend = !inactive && uiKey(box, view.windowApp.surface.keys.force_send);
        // The person's stop and restart typed exactly (nativeCommand) go on Enter whatever key the client policy binds to
        // submit: they are never refused (promptKey acts on them before the policy).
        if (!inactive && !send && !queue && !forceSend && model.tab(active).kind == TabKind::AI &&
                nativeCommand(model.tab(active).draft) != NativeCommand::None && uiKey(box, "Enter"))
            send = true;
        // Command-V reads the clipboard through the host, which cuts the text to the room left before the area sees it,
        // and hands it on in one event.
        if (!inactive && view.paste && uiKey(box, view.windowApp.surface.keys.paste)) {
            view.paste();
        }
        // A copy or a cut of a selection that holds a quote is the draft's Markdown, the quote's `> ` lines whole; the
        // cut takes the quote whole. Any other selection the area copies and cuts itself.
        const auto& shown = promptShownOf(view, model.tab(active).draft);
        bool quoteSelected = false;
        if (!inactive && view.copy && view.prompt != kPrLayoutNodeNone && prUiFocus(ui) == view.prompt &&
                !prUiTextEditIsComposing(ui, view.prompt)) {
            const auto at = prUiTextEditSelection(ui, view.prompt);
            const std::size_t from = std::min(at.anchor, at.caret), to = std::max(at.anchor, at.caret);
            quoteSelected = shown.holdsQuote(from, to);
            if (quoteSelected) {
                const auto& keys = view.windowApp.surface.keys;
                const bool copy = uiKey(box, keys.copy);
                const bool cut = !copy && uiKey(box, keys.cut);
                const bool copied = (copy || cut) && view.copy(shown.draftText(model.tab(active).draft, from, to));
                if (copied) view.chirp(view.windowApp.surface.copyChirp);     // once, on the press (copyFrom)
                if (copied && cut) {
                    std::string left = shown.text;
                    left.erase(std::min(from, left.size()), to - from);
                    auto edited = editPrompt(model.tab(active).draft, shown, left, from);
                    model.set_draft(active, std::move(edited.draft));
                    view.promptShownCaret = uint32_t(promptShownOf(view, model.tab(active).draft).toShown(edited.caret));
                }
            }
        }
        if constexpr (style::kCommand != PrAppModifierFlag_Super) commandCopyAsSuper(box, quoteSelected);
        view.promptRows = promptRows();

        PrKitTextArea area{};
        area.key = prHashString(PrStringView{"prompt", 6}, 0);
        area.text = sv(promptShownOf(view, model.tab(active).draft).text);
        const PrKitTextAreaStyle promptText[kPromptStyles] = {
            {PrKitTextRole(look.prompt.bold ? PrKitTextRole_Strong : PrKitTextRole_Body), PrKitTone_Secondary},
            {quoteRole(), PrKitTone_Secondary},                     // kPromptQuote: a quote's text (quoteLook)
            {PrKitTextRole_BodyItalic, PrKitTone_Secondary},        // the faces of the person's Markdown (PromptStyle)
            {PrKitTextRole_Strong, PrKitTone_Secondary},
            {PrKitTextRole_Strong, PrKitTone_Secondary},
            {PrKitTextRole_Mono, PrKitTone_Secondary},
            {PrKitTextRole_Body, PrKitTone_Secondary}};      // kPromptHidden: a span's markers out of sight
        area.styles = promptText;
        area.styleCount = kPromptStyles;
        if (!inactive && view.windowApp.surface.focusPrompt && !view.promptDismissed && !view.find.open &&
                view.prompt != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.prompt) &&
                prUiFocus(ui) != view.prompt)
            prUiSetFocus(ui, view.prompt);
        const bool hadBuffer = view.promptBuffer != nullptr;
        promptStyledBuffer(area);
        // The edit takes the caller's buffer or the value afresh, so a change of form (a closing marker typed, or the
        // last one taken away) keeps the selection it had, on the same tab.
        const bool formChanged = hadBuffer != (view.promptBuffer != nullptr) && view.promptStyledTab == model.tab(active).id;
        view.promptStyledTab = model.tab(active).id;
        area.rows = view.promptRows;
        area.disabled = pickerInput;
        auto& highlight = kit->theme.palette.textSelection;
        const auto savedHighlight = highlight;
        const bool focused = !inactive && view.prompt != kPrLayoutNodeNone && prUiFocus(ui) == view.prompt;
        const auto priorSelection = view.prompt != kPrLayoutNodeNone ? prUiTextEditSelection(ui, view.prompt) : PrUiTextSelection{};
        const auto selected = focused ? priorSelection : PrUiTextSelection{};
        highlight = focused ? faded(promptPulse(selected.anchor != selected.caret, look.ui.selection_pulse_amplitude), look.ui.selection_opacity) : PrColor{};
        const auto selectionFill = highlight;
        PrLayoutNode edit = prKitTextArea(kit, box, area, PrKitFieldStyle{});
        view.textFields.push_back(edit);
        highlight = savedHighlight;
        if (formChanged && view.prompt != kPrLayoutNodeNone && !prUiTextEditIsComposing(ui, edit)) {
            const auto end = uint32_t(area.text.size);
            prUiTextEditSetSelection(ui, edit, PrUiTextSelection{std::min(priorSelection.anchor, end), std::min(priorSelection.caret, end)});
        }
        if (inactive || prUiFocus(ui) != edit) {
            textNodes(tree, edit, [&](PrLayoutNode leaf) {
                if (prLayoutTreeFrameOrder(tree, leaf) != kPrLayoutFrameNotCreated)
                    prLayoutTreeFrameSetHighlights(tree, leaf, nullptr, 0);
            });
        }
        PrKitPlace fill{};
        fill.flex = PrKitFlex_Fill;
        prKitPlace(kit, edit, fill);
        frameless(edit);
        promptMic(box);
        quoteAreaHeight(edit);
        // The area's value (its first child) is read off the last layout, so a round that builds the area for the
        // first time (a switch from the Dashboard, which has no prompt, or a tab chosen before the frame) finds none.
        // It reads the area's extent then, which the round's layout changes, so the frame runs another round and
        // shows the value in its weight and inked.
        const auto value = prLayoutNodeFirstChild(tree, edit);
        if (value == kPrLayoutNodeNone) {
            PrVec2 extent{};
            (void)prUiExtent(ui, edit, PrUiAxisFlag_Both, &extent);
        }
        // The prompt's own weight on the text, and not on a quote's (kPromptQuote: the regular weight). Emphasis keeps
        // the weight around it, so it is italic at that weight, as the person's bubble draws it.
        const auto promptFace = [&](PrLayoutNode node, PrTextEditStyle style) {
            if (style == kPromptQuote) return;
            const bool italic = style == kPromptEmphasis || style == kPromptStrongEmphasis;
            const bool strong = style == kPromptStrong || style == kPromptStrongEmphasis;
            if (look.prompt.bold) setFace(node, look.ui.bold_weight, italic);
            else if (italic) setFace(node, strong ? kit->theme.types[PrKitTextRole_Strong].weight : look.ui.normal_weight, true);
        };
        if (value != kPrLayoutNodeNone) {
            if (view.promptBuffer && prTextEditBufferStyleRunCount(view.promptBuffer.get()) != 0) {
                // A style's box takes the area's way with line feeds, spaces and wrapping (the kit's own collapses them),
                // and its face (promptFace; inline code the bubble's look, inlineCodeLook).
                const auto outer = prLayoutFontStyleRecord(tree,
                    prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, value)).groups[PrLayoutGroup_Font]);
                uint32_t offset = 0;
                std::vector<uint32_t> starts;
                std::vector<PrLayoutNode> walked;
                textNodes(tree, edit, [&](PrLayoutNode leaf) {
                    const auto box = prLayoutNodeParent(tree, leaf);
                    const auto size = uint32_t(prLayoutNodeText(tree, leaf).size);
                    starts.push_back(offset);
                    walked.push_back(leaf);
                    if (prLayoutTreeFrameOrder(tree, box) == kPrLayoutFrameNotCreated) { offset += size; return; }
                    auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, box));
                    auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
                    font.whiteSpaceCollapse = outer.whiteSpaceCollapse;
                    font.textWrapMode = outer.textWrapMode;
                    font.overflowWrap = outer.overflowWrap;
                    font.lineHeight = outer.lineHeight;
                    record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &font);
                    prLayoutTreeFrameSetStyle(tree, box, prLayoutStyleIntern(tree, &record));
                    const auto styleHere = prTextEditBufferStyleAt(view.promptBuffer.get(), offset);
                    const bool quoteText = styleHere == kPromptQuote;
                    if (quoteText) {
                        // The quote's lines are a block of their own, indented by the bar and its gap, so the bar
                        // stands on the prompt's one left edge (the caret's) and every line of the text, wrapped
                        // ones too, starts after the bar (quoteLook).
                        auto frame = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, box));
                        auto geometry = prLayoutBoxStyleRecord(tree, frame.groups[PrLayoutGroup_Box]);
                        geometry.display = PrLayoutDisplay_InlineBlock;
                        geometry.margin[PrRectSide_Left] = px(quoteLook().indent);
                        // One quote gap from the text above it, if any, and from the line below it, where the typing
                        // goes on, as the bubble it is sent in shows (quoteGap); a quote right under another has the
                        // one gap the other leaves under it.
                        const auto& quotes = view.promptShown.quotes;
                        const bool underQuote = std::any_of(quotes.begin(), quotes.end(),
                            [&](const PromptQuote& q) { return q.lineTo + 1 == offset; });
                        if (offset > 0 && !underQuote) geometry.margin[PrRectSide_Top] = px(quoteGap());
                        geometry.margin[PrRectSide_Bottom] = px(quoteGap());
                        frame.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &geometry);
                        prLayoutTreeFrameSetStyle(tree, box, prLayoutStyleIntern(tree, &frame));
                    }
                    if (styleHere == kPromptCode) inlineCodeLook(box);
                    else if (styleHere == kPromptHidden) hiddenLook(box);
                    else promptFace(box, styleHere);
                    // A style's box has an ink of its own (its tone), which stands over the value's: the prompt's text
                    // peak (prompt_style.text_peak, the whole draft's HDR brightness) is put on each box, or the draft
                    // drew in plain SDR white, dimmer than before it held a span. A quote keeps the muted ink
                    // (promptMarkdown) and a hidden marker none.
                    if (styleHere != kPromptQuote && styleHere != kPromptHidden)
                        ink(box, look.prompt.ink, false, std::clamp(prUiDisplay(ui).headroom, 1.f, look.prompt.textPeak));
                    if (quoteText) quoteLinePitch(box);
                    offset += size;
                });
                // The leaves walked are the last layout's. Where they are not yet one for each style run (the buffer was
                // made or its runs changed this round), the edit's new boxes are styled only in a round after the
                // layout that makes them: reading the extents of the leaves going away makes the frame run it, so the
                // frame that shows a run shows it in its face (no flicker when a closing marker is typed). A quote's
                // buffer is the exception in the frame that made it: the prompt grows a frame after its quote comes.
                const auto* runs = prTextEditBufferStyleRuns(view.promptBuffer.get());
                bool laid = starts.size() == prTextEditBufferStyleRunCount(view.promptBuffer.get());
                for (size_t i = 0; laid && i < starts.size(); ++i) laid = starts[i] == runs[i].start;
                // Reading the leaves alone is not enough: a leaf going away whose extent the new runs leave as it was (a
                // paste that wraps, so the old leaf and its successor both fill the line, as with DejaVu Sans on Linux)
                // asks for no other round, and the frame showed the markers of a span the paste completed in sight
                // until the next frame. So the round is asked for outright too (promptAnotherRound).
                if (!laid && !(view.promptBufferMade == view.time && !view.promptShown.quotes.empty())) {
                    for (const auto leaf : walked) {
                        PrVec2 extent{};
                        (void)prUiExtent(ui, leaf, PrUiAxisFlag_Both, &extent);
                    }
                    promptAnotherRound(box);
                }
            } else if (look.prompt.bold) {
                promptFace(value, kPromptText);
            }
        }
        // A quote's boxes are styled off the last layout (above), so a round that makes them is followed by one that
        // styles them; reading the area's extent makes the frame run it when the extent they change shows.
        // Not in the frame that made the buffer: the prompt grows a frame after its quote comes, as it always did.
        if (view.promptBuffer && view.promptBufferMade != view.time) {
            PrVec2 extent{};
            (void)prUiExtent(ui, edit, PrUiAxisFlag_Both, &extent);
            // The rows come from the text's height at the last layout (promptRows), which the styling changes.
            if (value != kPrLayoutNodeNone) (void)prUiExtent(ui, value, PrUiAxisFlag_Y, &extent);
        }
        view.prompt = edit;
        // The focus is the secret dialog's while it shows (secretDialog), and the account dialog's while it shows
        // (accountDialog): Prax's modal takes focus into its content, and its Escape closes it.
        if (!inactive && view.windowApp.surface.focusPrompt && prUiFocus(ui) != edit && !view.promptDismissed &&
                !view.find.open)
            prUiSetFocus(ui, edit);
        PrStringView changed{};
        const bool coming = view.cutComing;
        view.cutComing = false;     // the cut text, pushed for this frame, is in the area's events of its first round
        // A caret an edit left for this round (a quote removed whole, so the area's text was replaced), once the area
        // shows the new text.
        if (view.promptShownCaret && !inactive) {
            const auto at = std::min<uint32_t>(*view.promptShownCaret, uint32_t(view.promptShown.text.size()));
            prUiTextEditSetSelection(ui, edit, PrUiTextSelection{at, at});
            view.promptShownCaret.reset();
            view.promptAnchorBefore = view.promptCaretBefore = at;
        }
        bool edited = false;
        if (!inactive && prKitTextChanged(kit, edit, &changed)) {
            // What the area changed in what shows, as a change of the draft: a quote it touched goes whole
            // (prompt_quotes.h). A draft with no quote in it shows as it is, and takes the area's text as it is.
            const PromptShown before = view.promptShown;
            const auto selection = prUiTextEditSelection(ui, edit);
            auto change = editPrompt(model.tab(active).draft, before, std::string_view(changed.data, changed.size),
                                     selection.caret);
            // Text that came past the host's cut (pasted with no host, or typed into a selection the host had not yet
            // seen) is cut here.
            const PrStringView kept = cutText(PrStringView{change.draft.data(), change.draft.size()}, kPromptBytes);
            const std::size_t given = change.draft.size();
            model.set_draft(active, std::string(kept.data, kept.size));
            if (kept.size != given) {
                promptCut(view, given, kept.size, false);
            }
            const auto& now = promptShownOf(view, model.tab(active).draft);
            const auto caret = uint32_t(now.toShown(std::min(change.caret, kept.size)));
            if (now.text != std::string_view(changed.data, changed.size)) view.promptShownCaret = caret;
            else if (caret != selection.caret || selection.anchor != selection.caret)
                prUiTextEditSetSelection(ui, edit, PrUiTextSelection{caret, caret});
            view.promptAnchorBefore = view.promptCaretBefore = caret;
            edited = true;
            view.promptSettled = caret;
        }
        // The caret and the ends of a selection step over a quote as over one character, and a selection holds a
        // quote whole or not at all: an end a move left inside one goes to its far side (snapPromptOffset).
        if (!inactive && !edited && !view.promptShownCaret && !prUiTextEditIsComposing(ui, edit)) {
            const auto& now = promptShownOf(view, model.tab(active).draft);
            const auto selection = prUiTextEditSelection(ui, edit);
            const auto anchor = uint32_t(snapPromptOffset(now, view.promptAnchorBefore, selection.anchor));
            const auto caret = uint32_t(snapPromptOffset(now, view.promptCaretBefore, selection.caret));
            if (anchor != selection.anchor || caret != selection.caret)
                prUiTextEditSetSelection(ui, edit, PrUiTextSelection{anchor, caret});
            view.promptAnchorBefore = anchor;
            view.promptCaretBefore = caret;
            if (view.promptSettled && (anchor != caret || caret != *view.promptSettled)) view.promptSettled.reset();
        }
        // The faces and the markers in sight follow this round's edit and caret in the same frame (promptRestyleRound).
        if (!prUiTextEditIsComposing(ui, edit)) promptRestyleRound(box, promptShownOf(view, model.tab(active).draft).text);
        if (value != kPrLayoutNodeNone)
            ink(value, look.prompt.ink, false, std::clamp(prUiDisplay(ui).headroom, 1.f, look.prompt.textPeak));
        promptMarkdown(edit, selectionFill);
        view.promptQuoteBars.clear();
        promptQuoteBars(box, edit);
        promptCaret(box, edit);
        // The line about cut text stands for the draft as the cut left it, and goes once that draft changes.
        if (!view.cut.empty() && view.cutTab == model.tab(active).id) {
            if (coming) {
                view.cutDraft = model.tab(active).draft;
            } else if (view.cutDraft != model.tab(active).draft) {
                view.cut.clear();
                view.cutTab = ~std::size_t(0);
            }
        }
        if (!inactive && !composing) {
            if (send)
                submitPromptKey(active, "Enter");
            if (queue)
                submitPromptKey(active, "Command+Enter");
            if (forceSend)
                submitPromptKey(active, "Command+Shift+Enter");
        }
        // An AI's draft comes back with the caret at its end when switching tabs; a menu or modal opened and dismissed
        // on the same tab keeps the prompt's selection and caret where they were.
        if (inactive) {
            if (view.prompted != model.tab(active).id) view.prompted = ~std::size_t(0);
        } else if (view.prompted != model.tab(active).id) {
            view.prompted = model.tab(active).id;
            const auto& now = promptShownOf(view, model.tab(active).draft);
            uint32_t end = uint32_t(now.text.size());
            if (view.promptCaret) end = std::min(end, uint32_t(now.toShown(*view.promptCaret)));
            view.promptCaret.reset();
            view.promptShownCaret.reset();
            prUiTextEditSetSelection(ui, edit, PrUiTextSelection{end, end});
            view.promptAnchorBefore = view.promptCaretBefore = end;
        }
        // The prompt's history sees this round's draft and caret, so a browse an edit, a send or a caret move ended is
        // over by the next key (routePromptHistory; prompt_history.h observe).
        if (!pickerInput && !prUiTextEditIsComposing(ui, edit)) {
            const auto selection = prUiTextEditSelection(ui, edit);
            const auto& draft = model.tab(active).draft;
            view.promptHistory.observe({model.tab(active).id, view.promptSession(model.tab(active)), draft,
                selection.anchor == selection.caret && selection.caret == promptShownOf(view, draft).text.size()});
        }
    }

    // The secret dialog (docs/secrets.md), over whatever tab shows, drawn by the one modal (modalCard; no title bar, no
    // close box, no buttons: Glenn, 2026-12-05, "They do not match the style of nexus."). A value asked for (a secret an
    // AI asks for, the sign-in code, a vault entry to write) is the policy's "secret" modal: one line saying what to
    // paste and the masked field (Glenn, 2026-12-03: "It could be just a simple wide rounded box with one text and a big
    // entry dialog."). The vault's list of names is the selection dialog (selectionCard); a stored entry is "vault_entry",
    // its value masked and shown only while a press holds it; a wait or a message is "vault". Escape, or a press outside
    // the card, cancels the request (dismissModal). The value is never in the view: the field shows what
    // Secrets::typed() gives each round, masked by Prax, and each edit goes back through Secrets::type(). Nothing here
    // waits on the network or the disk: an answer is one action handed to the link thread (frame_host.h LinkSecrets),
    // and the card goes the round it is given.
    void secretDialog(PrLayoutNode window) {
        if (asking == nullptr) {
            if (view.secretShown != 0) {
                prKitSetOpen(kit, window, false);
                view.secretShown = 0;
                if (view.prompt != kPrLayoutNodeNone && view.windowApp.surface.focusPrompt &&
                        !view.promptDismissed && !view.find.open)
                    prUiSetFocus(ui, view.prompt);
                promptAnotherRound(window);
            }
            view.secretField = kPrLayoutNodeNone;
            return;
        }
        const bool fresh = view.secretShown != asking->id;
        if (fresh) {
            prKitSetOpen(kit, window, true);
            view.secretShown = asking->id;
            view.vaultSelection = 0;
        }
        if (asking->page == VaultPage::None || asking->page == VaultPage::Write ||
                asking->page == VaultPage::Saving) {
            askCard(window, fresh);
            return;
        }
        view.secretField = kPrLayoutNodeNone;
        const PrUiKey key = prHashString(sv("secret"), 0);
        const std::map<std::string, std::string> fields{{"account", asking->account}, {"what", asking->what},
                                                         {"why", asking->why}};
        PrLayoutNode card = kPrLayoutNodeNone;
        if (asking->page == VaultPage::Names && !asking->names.empty()) {
            // The selection dialog: the names, the highlighted one lit; Up and Down step it, wrapping; Enter or a press
            // opens it (selectorAction "vault:").
            auto& selected = view.vaultSelection;
            const auto count = asking->names.size();
            selected = std::min(selected, count - 1);
            std::vector<AccountItem> items{{uiFormat(windowModal("vault").title, fields), "", false}};
            for (std::size_t i = 0; i < count; ++i) items.push_back({asking->names[i], "vault:" + asking->names[i], i == selected});
            card = selectionCard(window, "secret", key, items);
            if (card != kPrLayoutNodeNone) {
                const auto& keys = view.windowApp.surface.keys;
                if (uiKey(card, keys.previous)) selected = (selected + count - 1) % count;
                if (uiKey(card, keys.next)) selected = (selected + 1) % count;
            }
        } else if (asking->page == VaultPage::Read) {
            card = modalCard(window, "secret", key, windowModal("vault_entry"), fields, view.secrets->typed(), {},
                             fresh).card;
        } else {
            card = modalCard(window, "secret", key, windowModal("vault"), fields).card;
        }
        // The person closed it (a press outside): the request is cancelled.
        if (card == kPrLayoutNodeNone && !fresh) {
            view.secrets->cancel();
            returnFocusToPrompt(window);
        }
    }

    // The ask card (Glenn, 2026-12-03: "It could be just a simple wide rounded box with one text and a big entry
    // dialog.", "so just give me a place to paste that, and then go ENTER", "it's a simple full modal", "as soon as you
    // paste the code in, the modal disappears"): the policy's "secret" modal, in the window's middle with the pulsing
    // orange outline; one centred line saying what to paste (askLine) and one long pill of a field, masked, focused.
    // Nothing else: no title bar, no close button, no "asked by", no reveal. A paste shows as masked dots; Enter gives
    // what is typed and closes the card in that round (a vault write stays open), never waiting on the server (the code
    // goes on in the background; a code the server turns down asks again, LinkSignIn::received). Escape or a press
    // outside cancels.
    void askCard(PrLayoutNode window, bool fresh) {
        const ModalAnswer answer = modalCard(window, "secret", prHashString(sv("secret"), 0), windowModal("secret"),
                                             {{"ask", askLine(*asking)}}, view.secrets->typed(), {}, false,
                                             asking->id);   // each ask its own field: a new ask starts empty
        if (answer.card == kPrLayoutNodeNone) {
            view.secretField = kPrLayoutNodeNone;
            if (!fresh) {
                view.secrets->cancel();
                if (view.prompt != kPrLayoutNodeNone && view.windowApp.surface.focusPrompt &&
                        !view.promptDismissed && !view.find.open)
                    prUiSetFocus(ui, view.prompt);
                promptAnotherRound(window);
            }
            return;
        }
        view.secretField = answer.field;
        if (answer.typed && asking->page != VaultPage::Saving) view.secrets->type(*answer.typed);
        // Paste shows masked dots centered in the pill; Enter submits.
        if (answer.enter && asking->page != VaultPage::Saving && !askValue(view.secrets->typed()).empty()) {
            modalCue(view, true);
            view.secrets->submit();
            if (asking->page != VaultPage::Write) {
                prKitSetOpen(kit, window, false);   // gone this round: the answer is on its way, nothing waits for it
                view.secretShown = 0;
                view.secretField = kPrLayoutNodeNone;
                if (view.prompt != kPrLayoutNodeNone && view.windowApp.surface.focusPrompt &&
                        !view.promptDismissed && !view.find.open)
                    prUiSetFocus(ui, view.prompt);
                promptAnotherRound(answer.card);    // and another round now, without it: this frame draws no card
            }
        }
    }

    // The ask card's field: one long pill across the card (its ends round, its height's half), in the prompt's fill and
    // border (prompt_style), with a line of room for the value.
    void askPill(PrLayoutNode edit, bool centred = false) {
        const float height = kit->theme.types[PrKitTextRole_Body].lineHeight + 2 * look.ui.bubble_padding_y * k() / 2;
        PrKitPlace place{};
        place.width = prKitPercent(100);
        place.height = prKitPx(height);
        place.margin.top = look.messageCard.headingGap * kit->theme.types[PrKitTextRole_Body].lineHeight;
        place.align = PrKitAlign_Stretch;
        prKitPlace(kit, edit, place);
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, edit));
        auto& group = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, group);
        decoration.background = prColor16FromColor(rgb(look.prompt.fill));
        for (int side = 0; side < PrRectSide_Count; ++side) {
            decoration.borderColor[side] = prColor16FromColor(rgb(look.prompt.border));
            decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
        }
        decoration.outlineWidth = prLayoutUnitFromPx(0);
        radius(decoration, height / 2);
        group = prLayoutDecorationStyleIntern(tree, &decoration);
        auto& boxGroup = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, boxGroup);
        for (auto& b : box.border) b = prLayoutUnitFromPx(look.ui.prompt_border_width);
        box.padding[PrRectSide_Left] = box.padding[PrRectSide_Right] = px(height / 2);
        boxGroup = prLayoutBoxStyleIntern(tree, &box);
        prLayoutTreeFrameSetStyle(tree, edit, prLayoutStyleIntern(tree, &record));
        if (const PrLayoutNode value = prLayoutNodeFirstChild(tree, edit); centred && value != kPrLayoutNodeNone) {
            auto valRecord = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, value));
            auto& fontGroup = valRecord.groups[PrLayoutGroup_Font];
            auto font = prLayoutFontStyleRecord(tree, fontGroup);
            font.textAlign = font.textAlignLast = PrLayoutTextAlign_Center;
            fontGroup = prLayoutFontStyleIntern(tree, &font);
            prLayoutTreeFrameSetStyle(tree, value, prLayoutStyleIntern(tree, &valRecord));
        }
    }

    // Both the window root and the detached account menu surface use these same policy bindings.
    void captureShortcuts(PrLayoutNode keys) {
        // A chord the platform handed over (View::forwardedChords) counts once, in this round, whatever follows.
        const auto forwarded = std::exchange(view.forwardedChords, {});
        // A modal owns its keys. The signed-out page underneath also binds arrows, Enter and Escape;
        // capturing those first would move its hidden picker instead of the visible sign-in card.
        if (view.accounts.dialog != AccountMenuView::Dialog::None || asking ||
                (view.serverChoice && view.serverChoice->asking())) return;
        std::vector<Shortcut> pressed;
        for (const auto& binding : view.windowApp.shortcuts) {
            // The account commands typed in the prompt are bound over the card's keys (client/window.star: a Nexus
            // command runs signed out too), so they fire with the card up; dropping them here left /account <email>
            // with no key at all while the card showed (Glenn, 2026-12-02, of it as /select:
            // "/select glenn@spacegame.dev" did nothing).
            // Help opens over the card too: the card is a new person's first screen (the cold runs, 2026-12-02); once
            // open, the sheet takes every key (FrameHost::route), so the card's Escape and Enter wait under it.
            if (view.selectorVisible() && binding.command != WindowCommand::SelectTab &&
                    binding.command != WindowCommand::AccountAction && binding.command != WindowCommand::AccountPicker &&
                    binding.command != WindowCommand::AccountMenu && binding.command != WindowCommand::Help)
                continue;
            if (view.secrets && view.secrets->showing()) continue;
            // Captured on every event of the key, its repeats too, so that a held chord reaches nothing under it; run
            // on its press only (uiKey above): a held Command-H toggled hide mode at the key's repeat rate, a flicker
            // (Glenn, 2026-12-04: "holding cmd-H toggles rapidly between hide and not hide"). The policy's
            // repeating_keys (the tab-switching chords: "for tab switching, it's OK to let them race") run at each repeat.
            const bool captured = prUiKeyCaptured(ui, keys, binding.key, binding.modifiers) &&
                (binding.repeats || !prUiKeyRepeated(ui));
            const bool handed = std::find(forwarded.begin(), forwarded.end(),
                std::pair{binding.key, binding.modifiers}) != forwarded.end();
            if (captured || handed)
                pressed.push_back(binding);
        }
        for (std::size_t i = 0; i < pressed.size(); ++i) {
            // A preceding key can select a different group in the same frame.
            if (i) updateApplication();
            const auto& bindings = view.windowApp.shortcuts;
            const auto active = std::find_if(bindings.begin(), bindings.end(), [&](const Shortcut& key) {
                return key.key == pressed[i].key && key.modifiers == pressed[i].modifiers;
            });
            if (active != bindings.end()) {
                ++view.bindingsRun;
                shortcut(*active);
            }
        }
    }

    bool pickerInput = false;

    bool tabMenuOpen() const {
        const bool sessionOpen = view.sessionMenu.gesture.open() && model.tab_count() &&
            model.tab(model.active()).id == view.sessionMenu.tab && !view.sessionMenu.rows.empty() &&
            asking == nullptr && !view.help.open;
        const bool accountOpen = view.accounts.gesture.open() && model.tab_count() &&
            model.tab(model.active()).id == view.accounts.tab && !view.accounts.rows.empty();
        const auto& panels = view.windowApp.panels;
        const bool phoneOpen = view.menuShown ||
            std::find(panels.begin(), panels.end(), Panel::Menu) != panels.end();
        return sessionOpen || accountOpen || phoneOpen;
    }

    bool modalCardOpen() const {
        if (!view.modal || asking != nullptr || !model.tab_count() ||
                model.tab(model.active()).id != view.modal->tab)
            return false;
        return view.windowApp.surface.modals.find(view.modal->id) != view.windowApp.surface.modals.end();
    }

    bool accountDialogOpen() const {
        return view.accounts.dialog != AccountMenuView::Dialog::None && model.tab_count() &&
            model.tab(model.active()).id == view.accounts.dialogTab && asking == nullptr;
    }

    bool promptInactive() const {
        return pickerInput || asking != nullptr || tabMenuOpen() || modalCardOpen() ||
            accountDialogOpen() || (view.serverChoice && view.serverChoice->asking());
    }

    void returnFocusToPrompt(PrLayoutNode roundNode) {
        if (!promptInactive() && view.prompt != kPrLayoutNodeNone && view.windowApp.surface.focusPrompt &&
                !view.promptDismissed && !view.find.open) {
            prUiSetFocus(ui, view.prompt);
            promptAnotherRound(roundNode);
        }
    }
    bool limitDrawn_ = false;   // limitPanel drew the limit offer's dialog this round
    PrLayoutNode popupParent_ = kPrLayoutNodeNone;   // the page's window this round: popups are declared under it
    std::vector<PrLayoutNode> modalLayers_{};         // the layers centreOverWholeWindow placed this round
    bool transcriptFlush_ = false;   // this round's panel meets the line under the tabs (transcript, flushTop)

    // The lock screen (View::lockScreen): one centred card with the lock's title and message, and nothing else of the
    // window. The nodes the rounds keep for the window's other parts are cleared, so nothing (the host's routing of
    // pastes and pointers into the prompt, the selection) reaches a part that is not drawn. The board is told it is
    // hidden, and the terminals are serviced as hidden tabs, so that their shells and page keep running unseen.
    void lockScreen(PrLayoutNode parent) {
        view.prompt = kPrLayoutNodeNone;
        view.promptQuoteBars.clear();
        view.promptBox = kPrLayoutNodeNone;
        view.transcript = kPrLayoutNodeNone;
        view.conversation = kPrLayoutNodeNone;
        view.boardBox = kPrLayoutNodeNone;
        view.secretField = kPrLayoutNodeNone;
        view.energyAnimating = false;
        view.breathing = false;
        view.dialogVisible = false;
        if (view.board != nullptr) view.board->hidden();
        if (view.terminals != nullptr) {
            for (std::size_t i = model.tab_count(); i-- > 0;) {
                const Tab& tab = model.tab(i);
                if (tab.kind != TabKind::Terminal) continue;
                if (view.terminals->ended(tab.id)) {
                    view.terminals->close(tab.id);
                    model.close_tab(i);
                } else {
                    view.terminals->update(tab.id);
                }
            }
            serviceClosedTerminals();
        }
        PrLayoutNode window = element(parent, Part::Window);
        popupParent_ = window;
        view.popups.clear();
        modalLayers_.clear();
        const auto card = prKitButton(kit, popupLayer(false), {.key = prHashString(sv("lock-screen"), 0)}, {});
        popupShown("lock", card);
        prLayoutTreeFrameSetStyle(tree, card, style(ui, look, Part::MessageCard));
        modalOutline(card);
        auto large = textStyle(PrKitTextRole_Display, PrKitTone_Inverse, PrKitTextAlign_Center);
        large.wrap = PrKitWrap_Wrap;
        label(card, view.lockScreen->title, large);
        auto small = textStyle(PrKitTextRole_BodySmall, PrKitTone_Inverse, PrKitTextAlign_Center);
        small.wrap = PrKitWrap_Wrap;
        label(card, view.lockScreen->message, small);
        // The keys are claimed on the outermost node of the round, as build does (no node has the focus here).
        const PrLayoutNode claim = parent != kPrLayoutNodeNone ? parent : window;
        const bool enter = uiKey(claim, view.windowApp.surface.keys.confirm, false);
        if ((prKitActivated(kit, card) || enter) && view.unlock) view.unlock();
        if (uiKey(claim, view.windowApp.surface.keys.dismiss, false) && view.hide) view.hide();
    }

    // The width of `text` in the tab label's unselected face (kTabRole), the face the account menu's rows are set in.
    float menuTextWidth(std::string_view text, PrKitTextRole role = kTabRole) {
        if (!view.windowShaper && !fallbackTabShaper)
            fallbackTabShaper.reset(prTextShaperCreate(PrTextShaperBackend_Default));
        auto* shaper = view.windowShaper ? view.windowShaper : fallbackTabShaper.get();
        if (!tabLayout) tabLayout.reset(prTextLayoutCreate());
        if (!shaper || !kit->fonts[role]) return float(text.size()) * kit->theme.types[role].size * 0.6f;
        const PrTextLayoutDesc desc{.text = sv(text), .font = kit->fonts[role], .shaper = shaper};
        prTextLayoutSet(tabLayout.get(), &desc);
        return std::ceil(prTextLayoutExtent(tabLayout.get()).x);
    }

    // Sets a node's box to `at` in the viewport (position fixed), above everything the round drew before it.
    void placeFixed(PrLayoutNode node, const MenuBox& at, unsigned fill, float opacity, float corner) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto& boxGroup = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, boxGroup);
        box.position = PrLayoutPosition_Fixed;
        box.inset[PrRectSide_Left] = px(at.left);
        box.inset[PrRectSide_Top] = px(at.top);
        box.inset[PrRectSide_Right] = box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
        box.width = px(at.width());
        box.height = px(at.height());
        boxGroup = prLayoutBoxStyleIntern(tree, &box);
        auto& decorationGroup = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, decorationGroup);
        decoration.background = prColor16FromColor(faded(rgb(fill), opacity));
        radius(decoration, corner);
        decorationGroup = prLayoutDecorationStyleIntern(tree, &decoration);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // Two shapes that meet are one shape (joined_shape.h; Glenn, 2026-12-05: "all inner and outer edges rounded as the two
    // join." and "I think this is our design language. No square edges."): the selected tab's highlight
    // (view.menuAnchor, `anchor`) and `panel`, the box of a menu `layer` placed under it, drawn as one filled outline in
    // the menu's fill, under the layer's rows; the tab's own fill goes, and its label stands over the shape. The one
    // builder for every surface anchored under the tab (the session menu, the touch account menu): none draws its own.
    // Returns the shape's node.
    PrLayoutNode joinedPanel(PrLayoutNode layer, const MenuBox& anchor, const MenuBox& panel, const AccountMenuStyle& s) {
        const JoinStyle join{.anchorRadius = look.tabs.selectedRadius * k(), .panelRadius = s.radius,
                             .joinRadius = s.joinRadius, .minStep = 1};
        const MenuBox all{std::min(anchor.left, panel.left), std::min(anchor.top, panel.top),
                          std::max(anchor.right, panel.right), panel.bottom};
        if (all.width() <= 0 || all.height() <= 0) return kPrLayoutNodeNone;
        const auto outline = joinedOutline(anchor, panel, join);
        PrPath* path = prPathCreate();
        const auto at = [&](JoinPoint p) { return PrVec2{p.x - all.left, p.y - all.top}; };
        // A quarter circle as one cubic: each control point this far from its end toward the corner its tangents meet at.
        constexpr float kQuarter = 0.5522847f;
        JoinPoint from = outline.start;
        prPathMoveTo(path, at(from));
        for (const auto& seg : outline.segments) {
            if (seg.curve) {
                const auto toward = [&](JoinPoint p) {
                    return JoinPoint{p.x + kQuarter * (seg.corner.x - p.x), p.y + kQuarter * (seg.corner.y - p.y)};
                };
                prPathCubicTo(path, at(toward(from)), at(toward(seg.to)), at(seg.to));
            } else {
                prPathLineTo(path, at(seg.to));
            }
            from = seg.to;
        }
        prPathClose(path);
        const auto node = prLayoutTreeFrameReplaced(tree, layer, prHashString(sv("joined-shape"), 0),
                                                    style(ui, look, Part::SelectorLayer));
        placeFixed(node, all, s.fill, 0, 0);
        {
            // Under the rows: a stack level below theirs in the layer.
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
            auto& effectGroup = record.groups[PrLayoutGroup_Effect];
            auto effect = prLayoutEffectStyleRecord(tree, effectGroup);
            effect.zIndex = -1;
            effectGroup = prLayoutEffectStyleIntern(tree, &effect);
            prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
        }
        prLayoutTreeFrameSetNaturalSize(tree, node, PrLayoutNaturalSize{prLayoutUnitFromPx(all.width()),
                                                                        prLayoutUnitFromPx(all.height()), 0});
        const PrLayoutPathPart part{path, 0};
        PrLayoutContent content{.kind = PrLayoutContentKind_Path};
        content.path = PrLayoutPath{&part, 1, PrVec2{all.width(), all.height()}, prColor16FromColor(rgb(s.fill)),
                                    PrPathFillRule_NonZero, PrPathJoin_Round, PrPathCap_Round};
        prLayoutTreeFrameSetContent(tree, node, &content);
        prPathDestroy(path);       // the tree keeps a clone
        // The tab: the shape is its fill now, and its label stands over the shape (above the layer's stack level).
        if (view.menuAnchor != kPrLayoutNodeNone) {
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, view.menuAnchor));
            auto& decorationGroup = record.groups[PrLayoutGroup_Decoration];
            auto decoration = prLayoutDecorationStyleRecord(tree, decorationGroup);
            decoration.background = prColor16FromColor(PrColor{0, 0, 0, 0});
            decorationGroup = prLayoutDecorationStyleIntern(tree, &decoration);
            prLayoutTreeFrameSetStyle(tree, view.menuAnchor, prLayoutStyleIntern(tree, &record));
        }
        if (view.menuAnchorText != kPrLayoutNodeNone) {
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, view.menuAnchorText));
            auto& boxGroup = record.groups[PrLayoutGroup_Box];
            auto box = prLayoutBoxStyleRecord(tree, boxGroup);
            if (box.position == PrLayoutPosition_Static) box.position = PrLayoutPosition_Relative;
            box.zIndexed = 1;
            boxGroup = prLayoutBoxStyleIntern(tree, &box);
            auto& effectGroup = record.groups[PrLayoutGroup_Effect];
            auto effect = prLayoutEffectStyleRecord(tree, effectGroup);
            effect.zIndex = kJoinedLabelLevel;
            effectGroup = prLayoutEffectStyleIntern(tree, &effect);
            prLayoutTreeFrameSetStyle(tree, view.menuAnchorText, prLayoutStyleIntern(tree, &record));
        }
        return node;
    }

    // A row's box inside the menu: its height, and its fill (the row under the finger is lit).
    // The first row's top corners and the last row's bottom corners take the menu's own corner (`top`, `bottom`), so a
    // lit row never squares off the rounded menu (Glenn, 2026-12-04: "Can you please make the AI tab session menu
    // rounded").
    void placeRow(PrLayoutNode node, float height, float left, float right, std::optional<unsigned> fill, float opacity,
                  float top = 0, float bottom = 0) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto& boxGroup = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, boxGroup);
        box.position = PrLayoutPosition_Static;
        box.display = PrLayoutDisplay_Flex;
        for (auto& edge : box.inset) edge = prLayoutLengthAuto();
        box.height = px(height);
        box.minHeight = px(height);
        box.width = prLayoutLengthPercent(100);
        padding(box, 0, right, 0, left);
        boxGroup = prLayoutBoxStyleIntern(tree, &box);
        auto& flexGroup = record.groups[PrLayoutGroup_Flex];
        auto flex = prLayoutFlexStyleRecord(tree, flexGroup);
        flex.direction = PrLayoutFlexDirection_Row;
        flex.alignItems = PrLayoutAlignment_Center;
        flex.justifyContent = PrLayoutAlignment_SpaceBetween;
        flexGroup = prLayoutFlexStyleIntern(tree, &flex);
        auto& decorationGroup = record.groups[PrLayoutGroup_Decoration];
        auto decoration = prLayoutDecorationStyleRecord(tree, decorationGroup);
        decoration.background = fill ? prColor16FromColor(faded(rgb(*fill), opacity)) : prColor16FromColor(PrColor{0, 0, 0, 0});
        // radii: horizontal then vertical for each corner, from the top left clockwise.
        for (int i = 0; i < 8; ++i) decoration.radii[i] = px(i < 4 ? top : bottom);
        decorationGroup = prLayoutDecorationStyleIntern(tree, &decoration);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // The menu of the selected AI's live sessions under its tab (session_menu.h), while it shows: newest first, each row
    // a light for what that session's AI is doing (grey stopped, the state cursor's blue at work and red down) and its
    // label, the session the tab shows marked. Its top is just below the tab's highlight and its left edge on the
    // highlight's; each row's text starts where the tab label's text starts, in the tab label's size and the unselected
    // weight, cut with "…" and never wrapped. The row under the pointer, or the arrows' row, is lit.
    void sessionDropMenu(PrLayoutNode window) {
        auto& menu = view.sessionMenu;
        menu.node = menu.joined = kPrLayoutNodeNone;
        menu.rowNodes.clear();
        menu.rowTexts.clear();
        if (menu.gesture.open() && (!model.tab_count() || model.tab(model.active()).id != menu.tab || menu.rows.empty() ||
                asking != nullptr || view.help.open)) {
            menu.gesture.dismiss();     // the tab it drops from went, or a card came over it: it goes, nothing picked
            menu.tab = ~std::size_t(0);
            menu.rows.clear();
        }
        if (!menu.gesture.open()) return;
        const auto& s = view.windowApp.surface.accountMenu;
        const float em = kit->theme.types[kTabRole].size;
        const float light = std::round(0.5f * em);
        const float lightColumn = light + std::round(0.5f * em);
        const float markWidth = menuTextWidth(s.mark) + menuTextWidth(" ");
        float widest = 0;
        for (const auto& row : menu.rows)
            widest = std::max(widest, lightColumn + menuTextWidth(row.label) + (row.shown ? markWidth : 0));
        const float inset = menu.textInset >= 0 ? menu.textInset : s.paddingX;
        AccountMenuStyle placed = s;
        placed.paddingX = std::max(inset, 0.0f);
        menu.layout = layoutSessionMenu(menu.anchor, menu.rows.size(), widest, em, view.extent.x, placed);
        const auto layer = element(window, Part::SelectorLayer);
        // Joined, the shape under the rows carries the fill (joinedPanel); else the layer's own box does.
        placeFixed(layer, menu.layout.menu, s.fill, s.join ? 0 : 1, s.radius);
        menu.node = layer;
        if (s.join) menu.joined = joinedPanel(layer, menu.anchor, menu.layout.menu, s);
        const auto hovered = menu.gesture.hovered();
        for (std::size_t i = 0; i < menu.rows.size(); ++i) {
            const auto& row = menu.rows[i];
            const auto node = prUiElement(ui, layer, prHashString(sv("session-menu-row"), row.id),
                                          style(ui, look, Part::SelectorLayer), 0);
            const bool lit = hovered && *hovered == i;
            placeRow(node, menu.layout.rows[i].height(), placed.paddingX, s.paddingX,
                     lit ? std::optional<unsigned>(s.hoverFill) : std::nullopt, s.hoverOpacity,
                     i == 0 ? s.radius : 0, i + 1 == menu.rows.size() ? s.radius : 0);
            {
                // The light, then the label from the left; the mark at the right end.
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
                auto& flexGroup = record.groups[PrLayoutGroup_Flex];
                auto flex = prLayoutFlexStyleRecord(tree, flexGroup);
                flex.justifyContent = PrLayoutAlignment_FlexStart;
                flexGroup = prLayoutFlexStyleIntern(tree, &flex);
                prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
            }
            const auto dot = prUiElement(ui, node, prHashString(sv("session-menu-light"), row.id),
                                         style(ui, look, Part::SelectorLayer), 0);
            {
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, dot));
                auto& boxGroup = record.groups[PrLayoutGroup_Box];
                auto box = prLayoutBoxStyleRecord(tree, boxGroup);
                box.position = PrLayoutPosition_Static;
                for (auto& edge : box.inset) edge = prLayoutLengthAuto();
                box.width = box.minWidth = box.height = box.minHeight = px(light);
                box.margin[PrRectSide_Right] = px(lightColumn - light);
                boxGroup = prLayoutBoxStyleIntern(tree, &box);
                auto& decorationGroup = record.groups[PrLayoutGroup_Decoration];
                auto decoration = prLayoutDecorationStyleRecord(tree, decorationGroup);
                // The cursor's own colours, by its look (cursorLook): the scanner's blue at work, busy or in tools
                // alike, never cursor_working's orange, which no cursor draws; its red when down; grey otherwise
                // (Glenn, 2026-12-10: "the circle should correspond to the cursor color for the AI").
                const CursorLook drawn = cursorLook(row.state);
                decoration.background = prColor16FromColor(drawn == CursorLook::Pulse
                    ? rgb(look.transcriptStyle.scannerInk.value_or(look.tabs.selectedFill))
                    : drawn == CursorLook::Red ? cursorFill(look, row.state, 0) : rgb(look.tabs.ink));
                radius(decoration, light / 2);
                decorationGroup = prLayoutDecorationStyleIntern(tree, &decoration);
                auto& flexGroup = record.groups[PrLayoutGroup_Flex];
                auto flex = prLayoutFlexStyleRecord(tree, flexGroup);
                flex.grow = flex.shrink = 0;
                flex.basis = prLayoutLengthAuto();
                flexGroup = prLayoutFlexStyleIntern(tree, &flex);
                prLayoutTreeFrameSetStyle(tree, dot, prLayoutStyleIntern(tree, &record));
            }
            const float room = menu.layout.textMax - lightColumn - (row.shown ? markWidth : 0);
            const auto shown = ellipsize(row.label, room, [&](std::string_view t) { return menuTextWidth(t); });
            auto appearance = textStyle(kTabRole, PrKitTone_Primary);
            appearance.wrap = PrKitWrap_Clip;
            const auto text = label(node, shown, appearance);
            ink(text, s.ink);
            {
                auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, text));
                auto& flexGroup = record.groups[PrLayoutGroup_Flex];
                auto flex = prLayoutFlexStyleRecord(tree, flexGroup);
                flex.grow = 1;
                flexGroup = prLayoutFlexStyleIntern(tree, &flex);
                prLayoutTreeFrameSetStyle(tree, text, prLayoutStyleIntern(tree, &record));
            }
            if (row.shown) {
                const auto mark = label(node, s.mark, appearance);
                ink(mark, s.markInk);
            }
            menu.rowNodes.push_back(node);
            menu.rowTexts.push_back(text);
        }
    }

    // The image menu (image_copy.h; issue #1098), while it shows: one row, ui_text image_copy, at the press that opened
    // it, in the account menu's look (account_menu's fill, ink, row height, padding and corners), its row lit under the
    // pointer or by the arrows. It goes with nothing done when its tab is no longer shown or a card came over it. A
    // finger held on an image asks a frame each round until it copies or lets go (tickImageLongPress).
    void imageDropMenu(PrLayoutNode window) {
        if (view.longPress.armed()) view.energyAnimating = true;
        auto& menu = view.imageMenu;
        menu.node = kPrLayoutNodeNone;
        if (menu.gesture.open() && (!model.tab_count() || model.tab(model.active()).id != menu.tab ||
                asking != nullptr || view.help.open))
            menu.gesture.cancel();
        if (!menu.gesture.open()) return;
        const auto& s = view.windowApp.surface.accountMenu;
        const std::string& text = look.words.image_copy;
        menu.layout = layoutImageMenu(menu.x, menu.y, 1, menuTextWidth(text), view.extent.x, view.extent.y, s);
        const auto layer = prUiElement(ui, window, prHashString(sv("image-menu"), 0), style(ui, look, Part::SelectorLayer), 0);
        placeFixed(layer, menu.layout.menu, s.fill, 1, s.radius);
        menu.node = layer;
        const auto row = prUiElement(ui, layer, prHashString(sv("image-menu-row"), 0), style(ui, look, Part::SelectorLayer), 0);
        const bool lit = menu.gesture.lit() == std::optional<std::size_t>(0);
        placeRow(row, menu.layout.rows[0].height(), s.paddingX, s.paddingX,
                 lit ? std::optional<unsigned>(s.hoverFill) : std::nullopt, s.hoverOpacity, s.radius, s.radius);
        {
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, row));
            auto& flexGroup = record.groups[PrLayoutGroup_Flex];
            auto flex = prLayoutFlexStyleRecord(tree, flexGroup);
            flex.justifyContent = PrLayoutAlignment_FlexStart;    // aligned left, as every row
            flexGroup = prLayoutFlexStyleIntern(tree, &flex);
            prLayoutTreeFrameSetStyle(tree, row, prLayoutStyleIntern(tree, &record));
        }
        auto appearance = textStyle(kTabRole, PrKitTone_Primary);
        appearance.wrap = PrKitWrap_Clip;
        const auto shown = ellipsize(text, menu.layout.textMax, [&](std::string_view t) { return menuTextWidth(t); });
        ink(label(row, shown, appearance), s.ink);
    }

    // The account menu under the active AI's tab (account_menu.h), while the finger that opened it is down: one row per
    // signed-in account, the current one marked, then look.words.sign_in_another. Its top is just below the tab's
    // highlight and its left edge on the highlight's; each row's text starts where the tab label's text starts, in the
    // tab label's size and the unselected weight, cut with "…" and never wrapped. Nothing about the tab changes.
    void accountDropMenu(PrLayoutNode window) {
        auto& menu = view.accounts;
        menu.node = menu.joined = kPrLayoutNodeNone;
        menu.rowNodes.clear();
        menu.rowTexts.clear();
        if (!menu.gesture.open() || !model.tab_count() || model.tab(model.active()).id != menu.tab || menu.rows.empty())
            return;
        const auto& s = view.windowApp.surface.accountMenu;
        float widest = 0;
        const float markWidth = menuTextWidth(s.mark) + menuTextWidth(" ");
        for (const auto& row : menu.rows) widest = std::max(widest, menuTextWidth(row.signIn ? look.words.sign_in_another : row.text) + (row.current ? markWidth : 0));
        const float inset = menu.textInset >= 0 ? menu.textInset : s.paddingX;
        AccountMenuStyle placed = s;
        placed.paddingX = std::max(inset, 0.0f);
        menu.layout = layoutAccountMenu(menu.anchor, menu.rows.size(), widest, kit->theme.types[kTabRole].size,
                                        view.extent.x, placed);
        const auto layer = element(window, Part::SelectorLayer);
        // Joined, the shape under the rows carries the fill (joinedPanel); else the layer's own box does.
        placeFixed(layer, menu.layout.menu, s.fill, s.join ? 0 : 1, s.radius);
        menu.node = layer;
        if (s.join) menu.joined = joinedPanel(layer, menu.anchor, menu.layout.menu, s);
        const auto hovered = menu.gesture.hovered();
        for (std::size_t i = 0; i < menu.rows.size(); ++i) {
            const auto& row = menu.rows[i];
            const auto node = prUiElement(ui, layer, prHashString(sv(row.signIn ? std::string("+sign-in") :
                                              !row.action.empty() ? "+" + row.action : row.account), 0),
                                          style(ui, look, Part::SelectorLayer), 0);
            const bool lit = hovered && *hovered == i;
            placeRow(node, menu.layout.rows[i].height(), placed.paddingX, s.paddingX,
                     lit ? std::optional<unsigned>(s.hoverFill) : std::nullopt, s.hoverOpacity,
                     i == 0 ? s.radius : 0, i + 1 == menu.rows.size() ? s.radius : 0);
            const float room = menu.layout.textMax - (row.current ? markWidth : 0);
            const auto shown = ellipsize(row.signIn ? look.words.sign_in_another : row.text, room, [&](std::string_view t) { return menuTextWidth(t); });
            auto appearance = textStyle(kTabRole, PrKitTone_Primary);
            appearance.wrap = PrKitWrap_Clip;
            const auto text = label(node, shown, appearance);
            ink(text, s.ink);
            if (row.current) {
                const auto mark = label(node, s.mark, appearance);
                ink(mark, s.markInk);
            }
            menu.rowNodes.push_back(node);
            menu.rowTexts.push_back(text);
        }
    }

    // The signed-in accounts dialog and the /account card (openAccountDialog): the selection dialog (selectionCard), over
    // the AI's page, as the model picker is (Glenn, 2026-12-05, of the toolkit dialogs they were: "They do not match the
    // style of nexus."). The first lists the signed-in accounts, the current one marked, and look.words.sign_in_another;
    // /account all linked accounts, signed in or not. Up and Down step the highlight, wrapping (FrameHost::event); Enter
    // or a press picks (selectorAction "signed:", "login:"); Escape or a press outside closes it, changing nothing.
    // (/logout asks with the policy's logout modal.)
    void accountDialog(PrLayoutNode window) {
        auto& menu = view.accounts;
        using Dialog = AccountMenuView::Dialog;
        if (menu.dialog != Dialog::None && (!model.tab_count() || model.tab(model.active()).id != menu.dialogTab ||
                asking != nullptr))
            menu.dialog = Dialog::None;
        if (menu.dialog == Dialog::None) {
            if (menu.dialogShown) {
                prKitSetOpen(kit, window, false);
                menu.dialogShown = false;
            }
            return;
        }
        const bool fresh = !menu.dialogShown;
        if (fresh) {
            prKitSetOpen(kit, window, true);
            menu.dialogShown = true;
        }
        const std::string& title = menu.slotPicker() ? look.words.sign_in_title : look.words.account_title;
        const PrUiKey key = prHashString(sv(std::string("account-dialog/") + title), 0);
        const auto count = menu.dialogRows.size();
        if (count) menu.loginHighlighted = std::min(menu.loginHighlighted, count - 1);
        std::vector<AccountItem> items{{look.words.account_title, "", false}};
        if (menu.slotPicker()) {
            if (!count) items.push_back({look.words.no_linked_accounts, "", false});
            for (std::size_t i = 0; i < count; ++i) {
                const auto& row = menu.dialogRows[i];
                items.push_back({row.text, "login:" + row.account, i == menu.loginHighlighted});
            }
        } else if (!count) {
            items.push_back({uiFormat(look.words.no_signed_in_account, {{"ai", std::string(model.tab(model.active()).displayName())}}), "", false});
        } else {
            // A row's text is cut with "…" to the card's inside, and never past account_menu.dialog_text_em of the row's
            // text: a long email never runs out of the card, on an iPad or an iPhone (`accountDialogRowsStayInTheCard`).
            // The current account carries the menu's mark before it.
            const auto& s = view.windowApp.surface.accountMenu;
            const float card = std::min(look.messageCard.selectorWidthEm * look.ui.body_size * k(),
                                        view.extent.x / (1 + 2 * look.messageCard.sideExtension / 100));
            const float room = std::max(0.0f, std::min(s.dialogTextEm * kit->theme.types[kDialogRowRole].size,
                                                       card - 2 * look.ui.bubble_padding_x * k()));
            for (std::size_t i = 0; i < count; ++i) {
                const auto& row = menu.dialogRows[i];
                const std::string mark = row.current ? s.mark + " " : std::string();
                const std::string shown = mark + ellipsize(row.signIn ? look.words.sign_in_another : row.text,
                    room - (mark.empty() ? 0 : menuTextWidth(mark, kDialogRowRole)),
                    [&](std::string_view t) { return menuTextWidth(t, kDialogRowRole); });
                items.push_back({shown, "signed:" + std::to_string(i), i == menu.loginHighlighted});
            }
        }
        const PrLayoutNode card = selectionCard(window, menu.slotPicker() ? "account_modal" : "account_dialog", key, items);
        if (card == kPrLayoutNodeNone) {
            // Prax's own dismissal (a press outside): closed, nothing changed.
            menu.dialogShown = false;
            if (!fresh) {
                menu.dialog = Dialog::None;
                returnFocusToPrompt(window);
            }
        }
    }

    void build(PrLayoutNode parent) {
        if (view.lockScreen) {
            lockScreen(parent);
            return;
        }
        // A dashboard tab selected on its press (select) has its page's latest local frame prepared behind it: once
        // the board has it the preparation ends. The selection never waits for it.
        if (view.pendingBoardId && view.board) {
            if (view.board->prepared()) {
                view.board->cancelPreparation();
                view.pendingBoardId.reset();
            } else prUiRequestFrame(ui);
        }
        PrLayoutNode window = element(parent, Part::Window);
        view.tableFrames.clear();
        view.selection.begin(tree, model.tab_count() ? model.tab(model.active()).id : SIZE_MAX,
            model.tab_count() ? model.tab(model.active()).transcriptGeneration : 0);
        view.selection.imagePattern = look.words.image_clip_text;
        view.workNodes.clear();
        view.energyAnimating = false;
        view.breathing = false;     // until an AI's transcript draws a busy cursor this round
        // The window's keys are claimed on the outermost node of the round: the parent the host builds under (the
        // studio window's surface, the tree's root), else the window. With no focus, as on the sprint tab, which has no
        // prompt, Prax routes a key from the tree's root up (ui.cpp routeKey), so a claim on the window, below the root,
        // would never be reached; with focus, the node is still an ancestor of the focused prompt or terminal.
        const PrLayoutNode keys = parent != kPrLayoutNodeNone ? parent : window;
        // nexus's Command chords are captured, not claimed: a capture routes ahead of every claim (pr/ui.h
        // prUiKeyCaptured), so they win in every tab, a terminal's included. That matters off macOS, where Command is
        // Alt and Prax's terminal claims every Alt chord for its shell (terminal.cpp claimKeys), which keeps Alt as
        // Meta for every other key. Inside the overlay nexus takes its keys (AGENTS.md).
        asking = view.secrets ? view.secrets->showing() : nullptr;
        updateApplication();
        // The clear_session modal's yes (answerModal): /clear, as typed, on the tab it was asked on while it is in front.
        if (const auto asked = std::exchange(view.clearAsked, std::nullopt);
                asked && model.tab_count() && model.tab(model.active()).id == *asked)
            runTyped(model.active(), "/clear");
        pickerInput = view.selectorVisible() || view.accountPicker.has_value() || !view.choiceKind.empty();
        captureShortcuts(keys);
        view.sessionMenu.followStep = false;    // a tab key's, for its binding in this round alone
        // A key's row of the account menu, chosen since the last round (routeAccountMenu): its key's binding, run as
        // the key's own press runs it.
        // One tap is one press (#912): the binding runs once, whatever its repeats.
        for (const auto& touched : std::exchange(view.touchShortcuts, {})) {
            ++view.bindingsRun;
            shortcut(touched);
        }
        pickerInput = pickerInput || view.selectorVisible() || view.accountPicker.has_value() || !view.choiceKind.empty();
        serviceTerminals();
        // On a terminal tab Escape is not claimed: the terminal claims it for its shell. Command-Escape does nothing
        // there or on the sprint tab (it is captured below all the same). On the sprint tab Escape hides.
        const TabKind activeKind = model.tab_count() == 0 ? TabKind::AI : model.tab(model.active()).kind;
        const bool hides = activeKind != TabKind::Terminal;
        // While an input method composes, its Enter commits the composition and its Escape cancels it (the KeyDown comes
        // first, then CompositionEnd): read before the area takes this round's events.
        const bool composing = view.prompt != kPrLayoutNodeNone && prUiTextEditIsComposing(ui, view.prompt);
        // Escape hides the overlay (view.hide; unset in --windowed, where it does nothing). It is claimed
        // only while no tab is being dragged: a claim comes before Prax's own Escape, which cancels a drag (ui.cpp
        // routeKey), so during a drag Escape cancels it and hides nothing. While composing it is the input method's.
        // While the secret dialog shows, Escape is the dialog's (it cancels the request) and hides nothing.
        // So is it the account dialog's while that shows: Escape closes it, changes nothing and hides nothing.
        if (hides && !pickerInput && asking == nullptr && view.accounts.dialog == AccountMenuView::Dialog::None &&
                prUiDragging(ui) == nullptr &&
                uiKey(keys, view.windowApp.surface.keys.dismiss, false) && !composing && view.hide)
            view.hide();
        std::erase_if(view.sentFlashes, [&](const View::SentFlash& flash) {
            return view.time - flash.since >= look.transcriptStyle.personFlashSeconds;
        });
        const auto beforeStrip = model.active();
        strips(window);
        if (view.terminals) {
            PrVec2 content = view.extent;
            if (view.windowApp.surface.showTabs && model.tab_count())
                content.y -= look.tabs.height * k() + look.ui.strip_border_height + 2; // strip and divider
            view.terminals->startPending(content);
        }
        // A click on the sprint tab, selected already or not, takes its page back to the board (Board::home).
        if (beforeStrip == model.active() && view.windowApp.surface.showTabs && view.board && model.tab_count() && model.tab(model.active()).kind == TabKind::Dashboard &&
                prUiClicked(ui, view.tabNodes[model.active()], 0))
            view.board->home();
        // the strip may have selected or moved a tab: read the active tab again
        if (model.tab_count() != 0 && model.tab(model.active()).id != view.selectedId) {
            // A tab that shows because the selected one is gone (closed: its close cue spoke on the press) is no
            // selection of the person's, and plays no tab blip, which would cut the close cue 5 ms in.
            bool gone = view.selectedId != ~std::size_t(0);
            for (std::size_t i = 0; gone && i < model.tab_count(); ++i) gone = model.tab(i).id != view.selectedId;
            view.selectedId = model.tab(model.active()).id;
            if (!gone) view.chirp(view.windowApp.surface.tabChirp);
            if (view.selected)
                view.selected();
        }
        // Cut text on its way to a prompt this round does not build has nowhere to go (the focus left the prompt, and
        // the area does not see the event): nothing more is coming.
        if (model.tab_count() == 0 || model.tab(model.active()).kind != TabKind::AI || !view.promptOpen) {
            view.cutComing = false;
        }
        limitDrawn_ = false;
        page(window, composing);
        if (!limitDrawn_ && view.limitShown) {
            // The limit offer's dialog went with its panel (the choice was made, or the offer is gone).
            prKitSetOpen(kit, window, false);
            view.limitShown = false;
        }
        accountDropMenu(window);
        sessionDropMenu(window);
        imageDropMenu(window);
        accountDialog(window);
        const bool dialog = view.accountMenu != kPrLayoutNodeNone || asking != nullptr;
        if (dialog && !view.dialogVisible) view.chirp(view.windowApp.surface.dialogChirp);
        if (!dialog) view.energyAccount.clear();
        view.dialogVisible = dialog;
        view.displayedLimit = view.windowApp.limitOffer;
        if (!view.accountPicker && !view.accounts.slotPicker())
            view.lastHighlightedAccount.clear();
        secretDialog(window);
        serverDialog(window);
        policyModal(window);
        archivedDialog(window);
        view.help.bannerNode = kPrLayoutNodeNone;
        if (view.help.open) helpSheet(window);
        else {
            view.help.layer = view.help.card = view.help.scroller = view.help.content = view.help.closeKey =
                kPrLayoutNodeNone;
            view.help.dimDrawn = 0;
            helpBannerWarm(window);
        }
    }

    // THE modal builder: every modal card nexus draws is made here and nowhere else (tests/window/dialog_guard_scan.cmake
    // fails a toolkit dialog, or Prax's modal called anywhere but here: Glenn, 2026-12-05, "I want these to stop being
    // created. They are gross.", "They do not match the style of nexus."). Prax's modal, centred on the whole window (or at
    // its top where the view asks, modalStyle: iOS, above the on-screen keyboard), over the dimmed window; no title
    // bar, no close box. Its content is the rounded modal's (modalCard) or the selection dialog's (selectionCard). Returns
    // the card, or none once Prax's own dismissal (a press outside) closed it.
    PrLayoutNode modalLayer(PrLayoutNode window, PrUiKey key) {
        const PrLayoutNode card = prKitModal(kit, window, {.key = key}, modalStyle());
        dimDialogBackdrop(card);
        return card;
    }

    // A modal's declaration (window.star _modals, by id), or for a policy from before it was declared, the same modal
    // from the config's words: the server and secret dialogs are never unaskable.
    ModalSpec windowModal(const std::string& id) const {
        const auto& modals = view.windowApp.surface.modals;
        if (const auto it = modals.find(id); it != modals.end()) return it->second;
        ModalSpec spec;
        spec.action = id == "server" || id == "secret" ? id : "vault";
        if (id == "server") {
            spec.title = look.words.server_description;
            spec.titleLarge = false;
            spec.field = ModalField{"address", look.words.server_placeholder};
        } else if (id == "secret") {
            spec.title = "{ask}";
            spec.field = ModalField{"secret", {}};
        } else {
            spec.title = "{account}: {what}";
            if (id == "vault_entry") spec.field = ModalField{"held", {}};
            else spec.lines = {"{why}"};
        }
        return spec;
    }

    // What a modal's field did in this round (modalCard).
    struct ModalAnswer {
        PrLayoutNode card = kPrLayoutNodeNone;      // none: Prax's own dismissal (a press outside) closed it
        PrLayoutNode field = kPrLayoutNodeNone;     // the field typed into, or the held one
        bool enter = false;                         // Enter, on its press
        std::optional<std::string> typed;           // the field's text, changed in this round
        bool held = false;                          // a press holds the held field: its value shows
    };

    // The rounded modal (Glenn, 2026-12-04: "All modals should be one thing, with configuration passed in from
    // starlark"; "no rounded yes/no buttons", "just the question.", "enter/esc are implicit.", "we are MINIMAL here"): over
    // modalLayer, the message card's look (selectorModalCard: message_card's fill, ink and radius, the pulsing orange
    // outline), its declared title (`fields` filled in) and lines under it (a line that comes out empty is not drawn), and
    // its one field when it declares one: an address or a secret typed in (one long pill, focused; `value` is what it
    // holds, a secret masked by Prax), or a stored value shown masked and, only while a press holds it (never in the
    // `fresh` round), as `value` (Glenn: a secret is revealed by holding). `problem`, when there is one, goes under the
    // field. A card with a field is the wide one (message_card.ask_width_em). No title bar, no close box, no buttons:
    // Enter and Escape are implicit. Every modal nexus draws with words is this one.
    ModalAnswer modalCard(PrLayoutNode window, const char* kind, PrUiKey key, const ModalSpec& spec,
                          const std::map<std::string, std::string>& fields, std::string_view value = {},
                          std::string_view problem = {}, bool fresh = false, std::uint64_t fieldSalt = 0) {
        ModalAnswer answer;
        answer.card = modalLayer(window, key);
        if (answer.card == kPrLayoutNodeNone) return answer;
        const PrLayoutNode card = answer.card;
        popupShown(kind, card);
        selectorModalCard(card, spec.field ? look.messageCard.askWidthEm : look.messageCard.selectorWidthEm, false);
        // The title is centred across the card unless the declaration says title_align "left" (Glenn, 2026-12-04:
        // "CENTER THE TITLE HORIZONTALLY").
        auto title = textStyle(spec.titleLarge ? PrKitTextRole_Display : PrKitTextRole_Body, PrKitTone_Inverse,
                               spec.titleCentred ? PrKitTextAlign_Center : PrKitTextAlign_Start);
        title.wrap = PrKitWrap_Wrap;
        label(card, uiFormat(spec.title, fields), title);
        for (const auto& line : spec.lines) {
            const std::string text = uiFormat(line, fields);
            if (text.empty()) continue;
            auto style = textStyle(PrKitTextRole_Body, PrKitTone_Inverse,
                                   spec.titleCentred ? PrKitTextAlign_Center : PrKitTextAlign_Start);
            style.wrap = PrKitWrap_Wrap;
            label(card, text, style);
        }
        answer.enter = uiKey(card, view.windowApp.surface.keys.confirm);
        if (spec.field && spec.field->kind == "held") {
            // The stored value, masked; shown while a press holds it, masked again when it lifts.
            auto box = prLayoutBoxStyleDefault();
            box.display = PrLayoutDisplay_Block;
            box.boxSizing = PrLayoutBoxSizing_BorderBox;    // the pill's padding and border inside the card's width
            const float inset = std::max(0.0f, look.ui.bubble_padding_y * k() / 2 - look.ui.prompt_border_width);
            box.padding[PrRectSide_Top] = box.padding[PrRectSide_Bottom] = px(inset);
            auto record = prLayoutStyleDefault();
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
            const PrLayoutNode pill = prUiElement(ui, card, prHashString(sv("modal-held"), 0),
                                                  prLayoutStyleIntern(tree, &record), PrUiFlag_Pressable);
            askPill(pill);
            answer.field = pill;
            answer.held = !fresh && prUiIsPressed(ui, pill, 0);
            auto text = textStyle(PrKitTextRole_Body, PrKitTone_Primary, PrKitTextAlign_Center);
            text.wrap = PrKitWrap_Clip;
            label(pill, answer.held ? value : std::string_view("\u2022\u2022\u2022\u2022\u2022\u2022\u2022\u2022"), text);
        } else if (spec.field) {
            const bool secret = spec.field->kind == "secret";
            PrKitTextField field{};
            field.key = prHashString(sv("modal-field"), fieldSalt);
            field.text = sv(value);
            // What to type, in the empty field, whole where the system's font lets it fit the field, else cut with "…" at
            // its edge, measured in the field's own role against the pill's inside (the owner, 2026-12-02: "I have no
            // idea what to put in."; SF on an iPhone shows it whole, a wider fallback font on Linux does not).
            const auto role = secret ? PrKitTextRole_Body : PrKitTextRole_BodySmall;
            const float pillHeight = kit->theme.types[PrKitTextRole_Body].lineHeight + look.ui.bubble_padding_y * k();
            const float cardWidth = std::min(look.messageCard.askWidthEm * look.ui.body_size * k(),
                                             view.extent.x - 2 * look.ui.dialog_margin * k());
            const float room = std::max(0.0f, cardWidth - 2 * look.ui.bubble_padding_x * k() - pillHeight -
                                                  2 * look.ui.prompt_border_width);
            const std::string hint = ellipsize(spec.field->placeholder, room,
                                               [&](std::string_view t) { return menuTextWidth(t, role); });
            if (!hint.empty()) field.placeholder = sv(hint);
            // A secret masked, and kept out of the clipboard by Prax; an address with a keyboard with @, and no
            // capitals put in.
            field.inputKind = secret ? PrAppTextInputKind_Password : PrAppTextInputKind_Email;
            const PrLayoutNode edit = prKitTextField(kit, card, field,
                PrKitFieldStyle{.size = PrKitControlSize(secret ? PrKitControlSize_Lg : PrKitControlSize_Sm)});
            askPill(edit, secret);   // a secret's masked dots centred in the pill
            answer.field = edit;
            view.textFields.push_back(edit);
            if (prUiFocus(ui) != edit) prUiSetFocus(ui, edit);
            PrStringView changed{};
            if (prKitTextChanged(kit, edit, &changed)) answer.typed = std::string(changed.data, changed.size);
        }
        if (!problem.empty()) {
            auto line = textStyle(PrKitTextRole_BodySmall, kNoticeTone, PrKitTextAlign_Center);
            line.wrap = PrKitWrap_Wrap;
            label(card, problem, line);
        }
        return answer;
    }

    // The selection dialog, as the /model picker is (Glenn, 2026-12-05: lists are the selection dialog): over modalLayer,
    // the selector's card (accountSelector: the /account card's face and the pulsing outline), `items` its heading lines
    // (no action) and rows, the selected one lit and focused. Up and Down step the highlight, wrapping, and Enter or a
    // press picks the row, whose action goes to selectorAction; Escape or a press outside closes it. Returns the card, or
    // none once Prax's own dismissal closed it.
    PrLayoutNode selectionCard(PrLayoutNode window, const char* kind, PrUiKey key, const std::vector<AccountItem>& items) {
        const PrLayoutNode card = modalLayer(window, key);
        if (card == kPrLayoutNodeNone) return card;
        popupShown(kind, card);
        accountSelector(card, items, true);
        return card;
    }

    // `node`'s corners, all four, `r` px.
    void setCorners(PrLayoutNode node, float r) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto decoration = prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
        radius(decoration, std::max(0.0f, r));
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    // A modal card's corners: message_card.radius, the popups' corner.
    void roundCard(PrLayoutNode card) {
        if (card != kPrLayoutNodeNone) setCorners(card, look.messageCard.radius * k());
    }

    // A control in a modal (a button and its fill, a field, a row): message_card.selected_radius, the corner the
    // selector's selected row has. Returns the node.
    PrLayoutNode control(PrLayoutNode node) {
        if (node != kPrLayoutNodeNone) setCorners(node, look.messageCard.selectedRadius * k());
        return node;
    }

    bool square(PrLayoutNode node) {
        const auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        const auto d = prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
        return std::all_of(std::begin(d.radii), std::end(d.radii), [](PrLayoutLength l) { return l.bits == px(0).bits; });
    }

    // Every box this frame made under `node` that paints (a fill, a border or an outline) with square corners, made a
    // control (`control`): what Prax puts in a card of its own accord, such as a field's box. It walks the
    // children the frame made again, as they stood when the last frame was committed.
    void roundControls(PrLayoutNode node) {
        for (PrLayoutNode c = prLayoutNodeFirstChild(tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree, c)) {
            if (!(prLayoutNodeKind(tree, c) & PrLayoutNodeKindFlag_Box) ||
                    prLayoutTreeFrameOrder(tree, c) == kPrLayoutFrameNotCreated || prLayoutTreeFrameParent(tree, c) != node)
                continue;
            const auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, c));
            const auto d = prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
            bool paints = d.background.a > 0 || d.outlineStyle != PrDrawBorderStyle_None;
            for (int side = 0; side < PrRectSide_Count; ++side) paints = paints || d.borderStyle[side] != PrDrawBorderStyle_None;
            if (paints && square(c)) control(c);
            roundControls(c);
        }
    }

    // Once the frame's popups are built (buildWindow): each card round, and what paints in it never square.
    void roundPopups() {
        for (const auto& p : view.popups) {
            if (p.card == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, p.card) ||
                    prLayoutTreeFrameOrder(tree, p.card) == kPrLayoutFrameNotCreated)
                continue;
            if (square(p.card)) roundCard(p.card);
            roundControls(p.card);
        }
    }

    // The policy's modal that shows (View::modal), drawn from its declaration (window_app.h ModalSpec; window.star
    // _modals) by modalCard, the one way every modal is drawn: the question alone. Enter answers it in FrameHost::route
    // and Escape backs out in dismissModal, on their press; a press outside the card backs out, and a press on it does
    // nothing. Nothing under it takes input while it shows.
    void policyModal(PrLayoutNode window) {
        const ModalSpec* spec = nullptr;
        if (view.modal) {
            const auto& modals = view.windowApp.surface.modals;
            const auto it = modals.find(view.modal->id);
            const bool here = model.tab_count() && model.tab(model.active()).id == view.modal->tab;
            if (it == modals.end() || !here || asking != nullptr) view.modal.reset();
            else spec = &it->second;
        }
        if (!view.modal) {
            if (view.modalShown) prKitSetOpen(kit, window, false);
            view.modalShown = false;
            return;
        }
        if (!view.modalShown) {
            prKitSetOpen(kit, window, true);
            view.modalShown = true;
        }
        const ModalAnswer answer = modalCard(window, "modal", prHashString(sv("modal/" + view.modal->id), 0), *spec,
                                             view.modal->fields);
        if (answer.card == kPrLayoutNodeNone) {
            // Prax's own dismissal (a press outside): no.
            view.modalShown = false;
            answerModal(view, false);
            returnFocusToPrompt(window);
        }
        // The question alone: Enter answers it and Escape backs out; nothing on the card confirms (Glenn, 2026-12-05:
        // "There is not any YES or NO buttons.").
    }

    // Command-L's list (AGENTS.md "Sessions"; view.h ArchivedListView) is the selector the window policy declares for
    // choice_kind "load" (window.star), drawn and keyed as the model picker is (accountSelector; Glenn, 2026-12-05: "It
    // should just be a standard selection dialog, like with models, and for the current AI only"). Here, only its life:
    // it goes when its tab goes or a card comes over it, and the selector goes with it.
    void archivedDialog(PrLayoutNode) {
        auto& list = view.archived;
        if (list.open() && (!model.tab_count() || model.tab(model.active()).id != list.tab || asking != nullptr ||
                            view.choiceKind != "load"))
            list.close();
        if (!list.open() && view.choiceKind == "load") {
            view.choiceKind.clear();
            view.choiceValue.clear();
        }
    }

    // The server dialog (server_choice.h), on iOS where nothing names the server: the policy's "server" modal (modalCard),
    // saying what to type, one field with the kept server or what is typed, an example in it while it is empty, and the
    // reason the last Enter was not taken under it. Enter checks it: a good address is kept and used; a bad one stays,
    // with its reason. Escape or a press outside keeps the server there was; with none kept it opens again, as the window
    // has nothing to connect to.
    void serverDialog(PrLayoutNode window) {
        ServerChoice* choice = view.serverChoice;
        if (choice == nullptr || !choice->asking() || asking != nullptr) {
            if (view.serverShown) {
                prKitSetOpen(kit, window, false);
                view.serverShown = false;
            }
            return;
        }
        const bool fresh = !view.serverShown;
        if (fresh) {
            prKitSetOpen(kit, window, true);
            view.serverShown = true;
        }
        const std::string problem(choice->problem());
        const ModalAnswer answer = modalCard(window, "server", prHashString(sv("server"), 0), windowModal("server"), {},
                                             choice->typed(), problem);
        if (answer.card == kPrLayoutNodeNone) {
            view.serverShown = false;
            if (!fresh) {
                choice->cancel();
                returnFocusToPrompt(window);
            }
            return;
        }
        if (answer.typed) choice->type(*answer.typed);
        if (answer.enter) {
            modalCue(view, true);
            choice->submit();
        }
    }

    std::string policyUiState(const Tab* active) {
        std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> json(prJsonWriterCreate(), prJsonWriterDestroy);
        auto* w = json.get();
        const auto field = [&](std::string_view name, std::string_view value) {
            prJsonWriterKey(w, sv(name));
            prJsonWriterString(w, sv(value));
        };
        prJsonWriterBeginObject(w);
        prJsonWriterKey(w, sv("notch"));
        prJsonWriterBeginObject(w);
        for (const auto& [key, value] : {std::pair{"left", view.headerNotch.left}, {"top", view.headerNotch.top},
                                       {"right", view.headerNotch.right}, {"bottom", view.headerNotch.bottom}}) {
            prJsonWriterKey(w, sv(key)); prJsonWriterNumber(w, value);
        }
        prJsonWriterEndObject(w);
        // No clock where the system shows one (DeviceFacts::systemShowsClock): the policy draws none (clock_text "").
        if (view.calendar.valid && !view.device.systemShowsClock) {
            prJsonWriterKey(w, sv("clock"));
            prJsonWriterBeginObject(w);
            const auto number = [&](const char* key, int value) {
                prJsonWriterKey(w, sv(key)); prJsonWriterNumber(w, value);
            };
            number("weekday", view.calendar.weekday); number("day", view.calendar.day);
            number("month", view.calendar.month); number("year", view.calendar.year);
            number("hour", view.calendar.hour); number("minute", view.calendar.minute); number("second", view.calendar.second);
            prJsonWriterEndObject(w);
        }
        prJsonWriterKey(w, sv("tabs"));
        prJsonWriterBeginArray(w);
        for (std::size_t i = 0; i < model.tab_count(); ++i) {
            const auto& tab = model.tab(i);
            prJsonWriterBeginObject(w);
            field("kind", tab.kind == TabKind::AI ? "ai" : tab.kind == TabKind::Dashboard ? "dashboard" :
                          tab.kind == TabKind::Extension ? "extension" : "terminal");
            field("label", label(tab));
            field("group", tab.group);
            field("type", tab.type);
            prJsonWriterEndObject(w);
        }
        prJsonWriterEndArray(w);
        // A new terminal can be opened now (Terminals::available): the phone's list offers its New terminal row.
        prJsonWriterKey(w, sv("terminals"));
        prJsonWriterBool(w, view.terminals != nullptr && view.terminals->available());
        field("idiom", view.idiom);
        prJsonWriterKey(w, sv("menu"));
        prJsonWriterBool(w, view.phoneMenu);
        if (view.voice) {
            prJsonWriterKey(w, sv("voice"));
            prJsonWriterBeginObject(w);
            prJsonWriterKey(w, sv("listening"));
            prJsonWriterBool(w, view.voice->listening);
            prJsonWriterKey(w, sv("speaking"));
            prJsonWriterBool(w, view.voice->speaking);
            prJsonWriterEndObject(w);
        }
        prJsonWriterKey(w, sv("dismissed"));
        prJsonWriterBool(w, view.dismissedSignIn.has_value());
        prJsonWriterKey(w, sv("goal_active"));
        prJsonWriterBool(w, active && view.goal && !view.goal(active->id).empty());
        prJsonWriterKey(w, sv("help_visible"));
        prJsonWriterBool(w, view.help.open);
        prJsonWriterKey(w, sv("output_focused"));
        prJsonWriterBool(w, view.promptDismissed);
        if (active && active->kind == TabKind::AI && view.accountMenuRows) {
            if (auto rows = view.accountMenuRows()) {
                prJsonWriterKey(w, sv("signed_in_accounts"));
                prJsonWriterBeginArray(w);
                for (const auto& row : *rows) if (!row.signIn) prJsonWriterString(w, sv(row.account));
                prJsonWriterEndArray(w);
            }
        }
        // What /account takes after it, as the /account card shows it: Tab completes it (window.star).
        if (active && active->kind == TabKind::AI && view.accountLoginRows) {
            const auto rows = view.accountLoginRows();
            if (!rows.empty()) {
                prJsonWriterKey(w, sv("login_accounts"));
                prJsonWriterBeginArray(w);
                for (const auto& row : rows) prJsonWriterString(w, sv(row.text));
                prJsonWriterEndArray(w);
            }
        }
        prJsonWriterKey(w, sv("ai_selection"));
        prJsonWriterBool(w, view.selection.hasAI());
        prJsonWriterKey(w, sv("find_open"));
        prJsonWriterBool(w, active && view.find.open && view.find.tab == active->id);
        // The draft goes to WindowApplication::update on its own (ui.draft there), so a plain keystroke re-runs no rules.
        prJsonWriterKey(w, sv("logout"));
        prJsonWriterBool(w, active && active->draft == "/logout");
        if (active && active->kind == TabKind::AI) {
            field("choice_kind", view.choiceKind);
            field("choice_value", view.choiceValue);
        }
        // Command-L's list (the load selector, window.star): the AI's archived sessions held so far, newest first, and
        // whether more are coming, the list is complete, or the server could not say.
        if (active && active->kind == TabKind::AI && view.choiceKind == "load" && view.archived.open()) {
            prJsonWriterKey(w, sv("archived"));
            prJsonWriterBeginArray(w);
            for (const auto& row : view.archived.rows) {
                prJsonWriterBeginObject(w);
                field("id", std::to_string(row.id));
                field("label", row.label);
                prJsonWriterEndObject(w);
            }
            prJsonWriterEndArray(w);
            prJsonWriterKey(w, sv("archived_asking"));
            prJsonWriterBool(w, view.archived.asking);
            prJsonWriterKey(w, sv("archived_end"));
            prJsonWriterBool(w, view.archived.end);
            prJsonWriterKey(w, sv("archived_failed"));
            prJsonWriterBool(w, !view.archived.problem.empty());
        }
        if (active && active->kind == TabKind::AI && view.sessionCapabilities) {
            std::string modelName, effort, catalog;
            view.sessionCapabilities(modelName, effort, catalog);
            field("effort", effort);
            field("model", modelName);
            std::unique_ptr<PrJson, decltype(&prJsonDestroy)> parsed(prJsonCreate(), prJsonDestroy);
            if (!catalog.empty() && prJsonParse(parsed.get(), sv(catalog), nullptr) && prJsonKind(parsed.get(), 0) == PrJsonKind_Object) {
                prJsonWriterKey(w, sv("catalog"));
                prJsonWriterValue(w, parsed.get(), 0);
            }
        }
        if (active && active->kind == TabKind::AI && view.previewAccounts) {
            auto picker = view.accountPicker ? view.accountPicker : view.previewAccounts(0);
            if (picker) {
                field("current", picker->account);
                field("highlighted", picker->options[picker->highlighted].name);
                prJsonWriterKey(w, sv("accounts"));
                prJsonWriterBeginArray(w);
                for (const auto& row : picker->options) {
                    if (row.name == sync::kAutoAccountTarget) continue;
                    prJsonWriterBeginObject(w);
                    field("name", row.name);
                    field("label", row.label);
                    prJsonWriterEndObject(w);
                }
                prJsonWriterEndArray(w);
            }
        }
        prJsonWriterEndObject(w);
        const auto bytes = prJsonWriterText(w);
        return std::string(bytes.data, bytes.size);
    }

    void updateApplication() {
        const auto describe = [&] {
            const Tab* active = model.tab_count() ? &model.tab(model.active()) : nullptr;
            const char* kind = !active ? "empty" : active->kind == TabKind::AI ? "ai" :
                active->kind == TabKind::Terminal ? "terminal" : active->kind == TabKind::Dashboard ? "dashboard" : "extension";
            if (!active || view.choiceTab != active->id || (view.secrets && view.secrets->showing())) {
                view.choiceKind.clear();
                view.choiceValue.clear();
            }
            if (view.find.open && (!active || active->id != view.find.tab)) {
                view.find.open = false;
                view.find.field = kPrLayoutNodeNone;
            }
            // A tab's problem line shows on that tab alone; a closed tab's goes with it.
            if (active) view.followProblem(active->id);
            if (!view.problemLines.away.empty()) {
                sync::dropProblems(view.problemLines, [&](std::size_t id) {
                    for (std::size_t i = 0; i < model.tab_count(); ++i)
                        if (model.tab(i).id == id) return true;
                    return false;
                });
            }
            if (view.accountPicker && (!active || active->id != view.accountPicker->tab ||
                    (view.secrets && view.secrets->showing())))
                view.accountPicker.reset();
            auto account = active && active->kind == TabKind::AI && view.signInAccount ? view.signInAccount() : SignInAccount{};
            if (view.dismissedSignIn && (!active || view.dismissedSignIn->first != active->id ||
                    view.dismissedSignIn->second != account.name)) view.dismissedSignIn.reset();
            view.windowApp.update(*view.application, kind, active ? active->type : std::string(), view.promptOpen,
                !view.status.empty(), model.active(), model.tab_count(), active ? active->group : std::string(),
                std::move(account),
                view.accountPicker.has_value(),
                active && active->kind == TabKind::AI && view.limitOffer ? view.limitOffer() : LimitOffer{}, policyUiState(active),
                nullptr, active ? &active->draft : nullptr);
        };
        describe();
        // A client policy edit the window refused draws nothing in the person's window (Glenn, 2026-12-05: "please don't
        // show me stuff like this"; "this goes to the AI who did the request only."): the last good settings stay, the
        // reason is in the client log and goes back to whoever applied it (WindowApplication::update).
        if (view.tabGroupGeneration != view.windowApp.layoutGeneration) {
            model.set_tab_groups(view.windowApp.groups);
            view.tabGroupGeneration = view.windowApp.layoutGeneration;
            if (view.restoreTabLayout) view.restoreTabLayout();
            describe();
        }
    }

    // Enter on a focused AI selection: the selection goes into the draft as a quote (quoteForPrompt) at the prompt's
    // caret, the prompt takes the focus with the caret after the quote's two line feeds, and nothing is sent. Through
    // Model::insert_text alone: the prompt's own editing, paste and send are untouched. A quote past the prompt's room
    // is cut at a character, and the line saying how much was left out shows, as for a paste.
    void quoteSelection() {
        if (model.tab(model.active()).kind != TabKind::AI) return;
        const auto selected = view.selection.aiText([&](size_t entry) { return selectedReplyParts(view, entry); });
        view.selection.clear();
        quoteIntoPrompt(view, ui, selected, true);
    }

    // A new terminal tab, at the end of the terminals, with its shell (Command-T, the strip's + on iOS, the phone's New
    // terminal row); a shell that cannot start takes its tab away again, having said why.
    void openTerminal() {
        if (!view.terminals) return;
        const auto id = model.add_terminal();
        HitchScope scope(view.hitch, Phase::TerminalTab, std::uint32_t(id));
        if (!view.terminals->open(id))
            model.close_tab(model.active());
    }

    // Command-W on an AI's tab (`key`, the press) and /close typed (no key: never asking). Glenn, 2026-12-08: "please add
    // /close which means close the current AI tab session. When done this way there is no confirm dialog. When you are on
    // the last session for that AI tab, /close becomes /clear OK?", then of Command-W, "Same for if I do cmd-w" and "(but
    // cmd-w always has the confirm, if the session is dirty)". The primary conversation is never archived.
    //   - The new session's page, before the server made it (Command-N just pressed): closed in this frame, with no
    //     question, however many sessions the AI has (FrameHost closeNewSession; Glenn, 2026-12-04: "user input cmd-w
    //     must have instant feedback.").
    //   - Two live sessions or more: Command-W archives the session (FrameHost archiveSession, with its close cue),
    //     asking first ("Archive <session name>?") when it is dirty; /close closes it, the close /close always made (a
    //     final close, FrameHost closeSession, for the server to decide), with the close cue and no question. So a dirty
    //     session is still never archived unasked (models/SessionLife.tla DirtyNeverArchivedUnasked).
    //   - The AI's last live session: what /clear typed does (runTyped), the draft kept; Command-W asks first ("Clear
    //     <session name>?") when it is dirty. A window description that makes AI tabs closable keeps the close key's rule.
    //   - No live session (the primary conversation's tab, or one not shown yet): Command-W does the close key's rule
    //     (CloseTab), as before sessions; /close clears.
    // Dirty is Command-W's one test, unchanged since 2026-12-04 ("When is the cmd-w on dirty not going to prompt?" / "on
    // not dirty."): something typed, held or queued in the tab's prompt, or a session that holds more than notices
    // (sessionLooksClean), or ui_flags archive_clean_session_without_asking off.
    void closeShownSession(std::uint64_t lit, const Shortcut* key) {
        if (!lit && view.closeNewSession && view.closeNewSession()) return;
        const std::size_t live = view.sessionList ? view.sessionList().size() : 0;
        const std::uint64_t id = lit ? lit : view.shownSession ? view.shownSession() : 0;
        const Tab& tab = model.tab(model.active());
        const bool dirty = !(view.windowApp.surface.flags.archive_clean_session_without_asking && tab.draft.empty() &&
            tab.held.empty() && tab.queue.empty() && id && view.sessionLooksClean && view.sessionLooksClean(id));
        if (live < 2 && key && (live == 0 || view.windowApp.closable.value_or(false))) {
            Shortcut close = *key;
            close.command = WindowCommand::CloseTab;
            shortcut(close);
            return;
        }
        if (live >= 2 && id == 0) {
            view.problem = "This tab shows no session that can be archived.";
            return;
        }
        if (live < 2 && (!key || !dirty)) {
            runTyped(model.active(), "/clear");
            return;
        }
        if (!key) {
            if (!view.closeSession) return;
            view.chirpClosed();     // the close cue, once, on the press and before the close (view.h)
            view.closeSession();
            return;
        }
        if (!dirty) {
            if (view.archiveSession) view.archiveSession(id, true);    // its close cue: View::chirpClosed
            return;
        }
        // "Archive <session name>?" or "Clear <session name>?": the name its row in the session menu shows, else the
        // fresh-session word (Glenn, 2026-12-05: "nothing in it except \"Archive <session name>?\"").
        std::string name;
        if (view.sessionList)
            for (const auto& row : view.sessionList()) if (row.id == id) name = row.label;
        if (name.empty()) name = view.look->words.session_unnamed;
        openModalCard(view, live < 2 ? "clear_session" : "archive_session", id, {{"session", name}});
    }

    // `text` entered on the tab's prompt as if typed, through promptKey, the one path: the draft the tab had is kept
    // (nothing typed is lost). For /clear (closeShownSession) and the /name after /new.
    void runTyped(std::size_t active, const std::string& text) {
        const std::string draft = model.tab(active).draft;
        // The window's flag for a draft that is a Nexus command was read from the draft this frame: the text is one.
        const bool command = std::exchange(view.windowApp.surface.promptCommand, true);
        const bool query = std::exchange(view.windowApp.surface.promptQuery, false);
        model.set_draft(active, text);
        promptKey(active, "Enter");
        view.windowApp.surface.promptQuery = query;
        view.windowApp.surface.promptCommand = command;
        if (active < model.tab_count()) model.set_draft(active, draft);
    }

    // Command-Shift-T: the newest terminal Command-W closed whose shell is still kept comes back in the place it stood
    // among its group's tabs, shown and selected in this frame, its shell, screen and scrollback as they were (a tab of
    // a new id, the shell rekeyed to it: Model's add_terminal and move_tab, which Window.tla models). One whose shell
    // can no longer come back (it ended, or the server restarted) is ended and the next is tried; none kept, nothing.
    void reopenTerminal() {
        if (!view.terminals) return;
        while (auto c = view.closedTerminals.takeNewest()) {
            HitchScope scope(view.hitch, Phase::TerminalTab, std::uint32_t(c->id));
            if (view.terminals->ended(c->id) || !view.terminals->reopenable(c->id)) {
                view.terminals->close(c->id);
                continue;
            }
            const auto id = model.add_terminal();
            if (!view.terminals->rekey(c->id, id)) {
                model.close_tab(model.active());
                view.terminals->close(c->id);
                continue;
            }
            const std::size_t at = model.active();
            const std::string& group = model.tab(at).group;
            if (group == c->group) {
                std::size_t start = at;
                while (start > 0 && model.tab(start - 1).group == group) --start;
                const std::size_t to = start + std::min(c->slot, at - start);
                if (to != at) model.move_tab(at, to);
            }
            return;
        }
    }

    void shortcut(const Shortcut& key) {
        switch (key.command) {
            case WindowCommand::OutputSelection:
                if (view.selection.hasAI() && model.tab_count()) {
                    if (key.type == "dismiss") {
                        view.selection.clear();
                        view.promptDismissed = false;
                        if (view.prompt) prUiSetFocus(ui, view.prompt);
                    } else if (key.type == "quote") {
                        quoteSelection();
                    } else {
                        view.selection.moveAI(key.type == "previous" ? -1 : 1,
                            model.tab(model.active()).transcript.size() + 1,
                            [&](size_t entry) { return selectedReplyParts(view, entry); });
                    }
                }
                break;
            case WindowCommand::Find:
                if (key.type == "open") openFind();
                else if (!view.find.open) break;
                else if (key.type == "close") closeFind();
                else {
                    if (key.type == "next") view.find.matches.next();
                    else view.find.matches.previous();
                    view.find.reveal = true;
                }
                break;
            case WindowCommand::CopyMessage: {
                if (!model.tab_count() || model.tab(model.active()).kind != TabKind::AI) break;
                const Tab& tab = model.tab(model.active());
                std::optional<std::size_t> entry;
                if (const auto tip = view.selection.tip()) entry = tip->entry;
                else for (std::size_t i = tab.transcript.size(); i-- > 0;)
                    if (tab.transcript[i].kind == EntryKind::AI) { entry = i; break; }
                if (!entry) break;
                if (*entry < tab.transcript.size()) {
                    const Entry& e = tab.transcript[*entry];
                    copyText(copySource(e));
                } else if (const std::string* growing = view.growing ? view.growing(tab.id) : nullptr) {
                    copyText(*growing);
                }
                break;
            }
            case WindowCommand::ScrollTranscript: {
                PrLayoutScrollInfo info{};
                if (!view.transcript || !prLayoutNodeScrollInfo(tree, view.transcript, &info)) break;
                auto target = info.offset;
                if (key.type == "top") target.y = info.range.top;
                else if (key.type == "bottom") target.y = info.range.bottom;
                else {
                    const int64_t page = int64_t(info.portExtent.y.raw * look.ui.scroll_page_fraction);
                    const int64_t delta = key.type == "page_up" ? -page : page;
                    target.y.raw = static_cast<int32_t>(std::clamp<int64_t>(info.offset.y.raw + delta,
                        info.range.top.raw, info.range.bottom.raw));
                }
                prLayoutNodeSetScroll(tree, view.transcript, target);
                break;
            }
            case WindowCommand::ClearComposer: {
                if (view.cancelGoal) view.cancelGoal();
                // The attachments waiting above the prompt go with the draft, on the key, whether or not there is text
                // (Glenn, 2026-12-03: "obviously if i go cmd-delete the images / files queued up are removed."): each
                // removed as a click on its stamp removes it, and its stamp's picture is let go on the next draw.
                std::vector<std::uint64_t> pending;
                if (model.tab_count() && view.attachments && view.removeAttachment)
                    for (const auto* a : view.attachments->of(model.tab(model.active()).id)) pending.push_back(a->id);
                if (model.tab_count() && (!model.tab(model.active()).draft.empty() || !model.tab(model.active()).held.empty() ||
                        !pending.empty()))
                    view.chirp(view.windowApp.surface.discardChirp);
                for (const auto id : pending) view.removeAttachment(id);
                model.clear_composer(model.active());
                view.prompted = ~std::size_t(0);
                break;
            }
            case WindowCommand::ReplaceDraft:
                if (model.tab_count() && model.tab(model.active()).kind == TabKind::AI) {
                    model.set_draft(model.active(), key.type);
                    view.prompted = ~std::size_t(0);
                }
                break;
            case WindowCommand::SelectPrompt: {
                if (!model.tab_count() || model.tab(model.active()).kind != TabKind::AI ||
                        !view.prompt || prUiFocus(ui) != view.prompt || prUiTextEditIsComposing(ui, view.prompt)) break;
                auto selection = prUiTextEditSelection(ui, view.prompt);
                selection.caret = key.type == "start" ? 0 :
                    static_cast<uint32_t>(promptShownOf(view, model.tab(model.active()).draft).text.size());
                prUiTextEditSetSelection(ui, view.prompt, selection);
                break;
            }
            case WindowCommand::SelectTab: {
                const auto index = static_cast<std::size_t>(key.argument);
                const auto was = model.active();
                if (index < model.tab_count() && index != model.active()) view.keyboardTabSelection = true;
                select(index);
                // A tab key that found the session menu open, or following: the menu follows the selection
                // (routeSessionMenu, followSessionMenu).
                if (std::exchange(view.sessionMenu.followStep, false)) followSessionMenu(view, tree, model.active() != was);
                break;
            }
            case WindowCommand::MoveTab: {
                const auto from = model.active();
                if (model.tab_count() == 0 || (key.argument < 0 && from == 0)) break;
                const auto to = key.argument < 0 ? from - 1 : from + 1;
                if (model.move_tab(from, to) && view.moved) view.moved();
                break;
            }
            case WindowCommand::ResolveLimit:
                if (!view.accountPicker && view.displayedLimit == view.windowApp.limitOffer && view.resolveLimit) {
                    view.resolveLimit(view.displayedLimit, key.type);
                    updateApplication();    // the card goes in this round: the choice is made (window.star)
                }
                break;
            case WindowCommand::AccountAction:
                pickerInput = true;
                selectorAction(key.type);
                break;
            case WindowCommand::AccountPicker:
                if (view.pickerCommand) view.pickerCommand(key.type);
                break;
            case WindowCommand::AccountCommand:
                if (view.accountCommand) view.accountCommand(key.type);
                break;
            case WindowCommand::AccountMenu: {
                using Dialog = AccountMenuView::Dialog;
                pickerInput = true;
                if (key.type == "select" && model.tab_count()) {
                    std::istringstream input(model.tab(model.active()).draft);
                    std::string command, address, extra;
                    input >> command >> address;
                    if (command != "/account") break;
                    const auto& tab = model.tab(model.active());
                    const auto session = view.promptSession(tab);
                    const auto remember = [&] {
                        view.promptCommands.add(tab.id, session, commandPosition(tab, session), tab.draft);
                    };
                    if (!address.empty()) {
                        // /account <account> switches to it, signing in to it first when it is signed out, the same as
                        // the /account card's row (FrameHost::startLogin), and the card shows it as the one signing in.
                        auto& act = view.selectAccount;
                        if (input >> extra) { view.problem = uiFormat(look.words.select_usage, {{"command", command}}); break; }
                        const auto rows = view.accountLoginRows ? view.accountLoginRows() : std::vector<AccountMenuRow>{};
                        const auto match = accountNamed(rows, address);
                        if (!match || !act) {
                            // Nothing is sent and the draft stays: the problem names the accounts there are.
                            view.problem = noSuchAccount(rows, address);
                            break;
                        }
                        view.problem.clear();
                        remember();
                        model.set_draft(model.active(), {});
                        act(*match);
                        break;
                    }
                    if (openAccountDialog(view, Dialog::Select)) {
                        remember();
                        model.set_draft(model.active(), {});
                    }
                    break;
                }
                const auto dialog = key.type == "select" ? Dialog::Select : key.type == "logout" ? Dialog::Logout : Dialog::Account;
                if (openAccountDialog(view, dialog) && model.tab_count()) model.set_draft(model.active(), {});
                break;
            }
            case WindowCommand::HideMode:
                toggleHideMode();
                break;
            case WindowCommand::Help:
                // No key binds it (client/window.star: /help opens the sheet); a menu row's help command still does.
                // While it is open its input is helpInput's, which closes it.
                (void)openHelp(view);
                break;
            case WindowCommand::ReloadDashboard:
                // The policy binds it on dashboard tabs only; the tab is checked again here, as a key and a tab change
                // can land in one frame.
                if (view.board && model.tab_count() && model.tab(model.active()).kind == TabKind::Dashboard)
                    view.board->reload();
                break;
            case WindowCommand::Zoom:
                view.askedTextSteps = policy::textZoom(*view.application, {}, view.askedTextSteps,
                    key.argument, int(std::ceil((look.ui.zoom_min - 1) / look.ui.zoom_step)),
                    int(std::floor((look.ui.zoom_max - 1) / look.ui.zoom_step)));
                break;
            case WindowCommand::OpenTerminal:
                openTerminal();
                break;
            case WindowCommand::ReopenTerminal:
                reopenTerminal();
                break;
            case WindowCommand::OpenTab: {
                auto found = view.windowApp.types.find(key.type);
                if (found != view.windowApp.types.end()) {
                    model.open_extension(key.type, found->second.group, found->second.title);
                    view.extensionProblem.clear();
                }
                break;
            }
            case WindowCommand::CloseTerminal:
            case WindowCommand::CloseTab: {
                if (!model.tab_count()) break;
                const auto& tab = model.tab(model.active());
                if (tab.primaryChat()) break;
                const bool terminal = tab.kind == TabKind::Terminal;
                // Older window descriptions used separate primitives for terminals and extensions.
                const bool legacy = key.command == WindowCommand::CloseTerminal;
                if ((legacy && !terminal) || !view.windowApp.closable.value_or(legacy || tab.kind == TabKind::Extension))
                    break;
                const auto id = tab.id;
                view.chirpClosed();     // the close cue, once, on the press and before the close (view.h)
                if (tab.kind == TabKind::AI && view.dismissAI)
                    view.dismissAI(tab);
                const auto closing = model.active();
                if (terminal) {
                    if (closing > 0 && model.tab(closing - 1).group == tab.group)
                        model.select_tab(closing - 1);
                    else if (closing + 1 < model.tab_count() && model.tab(closing + 1).group == tab.group)
                        model.select_tab(closing + 1);
                }
                // Undo close (terminal_undo.h): a running shell is kept, out of every tab, for Command-Shift-T to
                // bring back in this place; its place is counted among its group's tabs before the tab goes.
                std::size_t slot = 0;
                for (std::size_t i = closing; i > 0 && model.tab(i - 1).group == tab.group; --i) ++slot;
                const std::string group = tab.group;
                model.dismiss_tab(closing);
                if (terminal && view.terminals) {
                    HitchScope scope(view.hitch, Phase::TerminalTab, std::uint32_t(id));
                    const AccountSurface& surface = view.windowApp.surface;
                    if (surface.terminalUndoCloseSeconds > 0 && surface.terminalUndoCloseKept > 0 &&
                        view.terminals->reopenable(id)) {
                        for (const std::size_t end : view.closedTerminals.keep(ClosedTerminal{id, group, slot, view.time},
                                 surface.terminalUndoCloseKept))
                            view.terminals->close(end);
                    } else {
                        view.terminals->close(id);
                    }
                }
                view.extensionProblem.clear();
                break;
            }
            case WindowCommand::InvokeService:
                if (model.tab_count() && model.tab(model.active()).kind == TabKind::Extension) {
                    const auto& tab = model.tab(model.active());
                    auto type = view.windowApp.types.find(tab.type);
                    if (!view.requestService || type == view.windowApp.types.end() || type->second.service.empty())
                        view.extensionProblem = look.words.service_required;
                    else
                        view.extensionProblem = view.requestService(type->second.service, tab.draft);
                }
                break;
            case WindowCommand::Stop:
                if (model.tab_count() && model.tab(model.active()).kind == TabKind::AI && view.stop)
                    view.stop();
                break;
            case WindowCommand::NewSession:
                // Command-N: a new session of the AI whose tab is in front, in that tab; the prompt keeps the caret.
                if (model.tab_count() && model.tab(model.active()).kind == TabKind::AI && view.newSession)
                    view.newSession();
                break;
            case WindowCommand::ArchivedSessions:
                openArchivedSessions(view, model);
                break;
            case WindowCommand::StepSession:
                // Command-Up/Down: the session menu opens under the AI's tab, the shown session lit, in this round
                // (routeSessionMenu moves the light while it is open). Nothing is shown until Enter.
                if (model.tab_count() && model.tab(model.active()).kind == TabKind::AI)
                    (void)commandSessionMenu(view, tree, key.argument);
                break;
            case WindowCommand::ArchiveSession: {
                // Command-W on an AI's tab: from the open session menu (session_menu_passes), the session lit there;
                // otherwise the one shown. It asks only when the session is dirty (closeShownSession).
                const std::uint64_t lit = std::exchange(view.sessionMenu.archiveRow, 0);
                if (!model.tab_count() || model.tab(model.active()).kind != TabKind::AI) break;
                closeShownSession(lit, &key);
                break;
            }
        }
    }

    // A layer fixed to the window's viewport (it never moves with a transcript's scroll or a panel's layout), from
    // `top` for `height` pixels across the whole width, its children centred.
    void fixedLayer(PrLayoutNode layer, float top, float height) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, layer));
        auto& group = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, group);
        box.position = PrLayoutPosition_Fixed;
        box.inset[PrRectSide_Left] = px(0);
        box.inset[PrRectSide_Top] = px(top);
        box.inset[PrRectSide_Right] = box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
        box.width = px(view.extent.x);
        box.height = px(std::max(0.0f, height));
        box.padding[PrRectSide_Bottom] = px(0);
        group = prLayoutBoxStyleIntern(tree, &box);
        prLayoutTreeFrameSetStyle(tree, layer, prLayoutStyleIntern(tree, &record));
    }

    // THE placement of every modal popup nexus draws (Glenn, 2026-12-03: "I want ALL modal popups to have code that
    // makes them centered horizontally and vertically across the ENTIRE SCREEN"; before him, 2026-11-29: "Please make
    // sure \"Disconnected\" is vertically aligned in the whole screen y middle", "all popups should be that way"):
    // `layer` becomes a box fixed to the window's viewport over the ENTIRE window, (0, 0) to the window's extent, the
    // strip included, never a band of it (below the strip, the content area, a panel), with its children centred across
    // and down; whatever the window's size and wherever a transcript is scrolled, a card put in it has its centre at
    // the window's centre. `passThrough`: the layer itself takes no pointer (its card still does), so the strip beneath
    // it can still be clicked (a terminal tab can be chosen under the "Disconnected" card); the help sheet's layer,
    // which takes every input, is not. No modal places itself any other way: each card is put in a layer from here
    // (popupLayer, the help sheet) and names itself with popupShown, which records the layer it stands in; the popup
    // test (tests/window/test_popups.cpp) fails a popup whose layer is not one of these, or not the whole window.
    // The modals made by modalLayer (the policy's modals, the secret, server and account dialogs) are placed by Prax's
    // modal, centred over the whole window by modalStyle; popupShown records Prax's overlay for them and the same
    // test holds them to it.
    void centreOverWholeWindow(PrLayoutNode layer, bool passThrough) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, layer));
        auto& group = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, group);
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.display = PrLayoutDisplay_Flex;
        box.position = PrLayoutPosition_Fixed;
        box.inset[PrRectSide_Left] = px(0);
        box.inset[PrRectSide_Top] = px(0);
        box.inset[PrRectSide_Right] = box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
        box.width = px(view.extent.x);
        box.height = px(view.extent.y);
        for (auto& side : box.margin) side = px(0);
        for (auto& side : box.padding) side = px(0);
        group = prLayoutBoxStyleIntern(tree, &box);
        auto& flexGroup = record.groups[PrLayoutGroup_Flex];
        auto flex = prLayoutFlexStyleRecord(tree, flexGroup);
        flex.direction = PrLayoutFlexDirection_Column;
        flex.alignItems = PrLayoutAlignment_Center;
        flex.justifyContent = PrLayoutAlignment_Center;
        flexGroup = prLayoutFlexStyleIntern(tree, &flex);
        if (passThrough) {
            auto& colorGroup = record.groups[PrLayoutGroup_Color];
            auto colors = prLayoutColorStyleRecord(tree, colorGroup);
            colors.pointerEvents = PrLayoutPointerEvents_None;
            colorGroup = prLayoutColorStyleIntern(tree, &colors);
        }
        prLayoutTreeFrameSetStyle(tree, layer, prLayoutStyleIntern(tree, &record));
        modalLayers_.push_back(layer);
    }

    // A modal's layer (centreOverWholeWindow), under the page's window; put the card in it. With `dim`, the tab beneath
    // the strip is dimmed behind it (message_card.backdrop_opacity); the strip itself is not dimmed (only the dim is
    // below the strip: the card's place is the whole window's middle).
    PrLayoutNode popupLayer(bool dim) {
        const PrLayoutNode parent = popupParent_ != kPrLayoutNodeNone ? popupParent_ : prLayoutTreeRoot(tree);
        if (dim) {
            const float header = std::min(view.headerHeight, view.extent.y / 2);
            const auto backdrop = element(parent, Part::SelectorLayer);
            fixedLayer(backdrop, header, view.extent.y - header);
            dimBackdrop(backdrop);
        }
        const auto layer = element(parent, Part::SelectorLayer);
        centreOverWholeWindow(layer, true);
        return layer;
    }

    // A popup's card, drawn this round, by its kind (View::popups), and the layer it stands in: the nearest of its
    // ancestors that centreOverWholeWindow placed, else Prax's overlay (modalLayer's modals), else none (a card placed
    // some other way, which the popup test fails).
    void popupShown(const char* kind, PrLayoutNode card) {
        if (card == kPrLayoutNodeNone) return;
        const PrLayoutNode overlay = prUiOverlay(ui);
        PrLayoutNode layer = kPrLayoutNodeNone;
        for (PrLayoutNode at = card; at != kPrLayoutNodeNone; at = prLayoutNodeParent(tree, at)) {
            if (std::find(modalLayers_.begin(), modalLayers_.end(), at) != modalLayers_.end() || at == overlay) {
                layer = at;
                break;
            }
        }
        view.popups.push_back({kind, card, layer});
    }

    // A lone line the window says in its own middle (the dashboard's wait or failure, the connecting word, a terminal
    // that cannot run, no tabs at all): the whole window's middle through popupLayer, never the content area's under
    // the strip (owner, 2026-11-29: "IT IS NOT VERTICALLY CENTERED"). Returns the column to put the line in. A second
    // line (the link's status) goes beneath the middle, so the first keeps the middle to itself.
    PrLayoutNode wholeWindowLine(const char* kind, bool below = false) {
        PrLayoutNode layer = kPrLayoutNodeNone;
        if (below) {
            const float line = look.ui.body_size * k();
            layer = element(popupParent_ != kPrLayoutNodeNone ? popupParent_ : prLayoutTreeRoot(tree), Part::SelectorLayer);
            fixedLayer(layer, view.extent.y / 2 + 1.5f * line, 3 * line);
        } else {
            layer = popupLayer(false);
        }
        const auto column = element(layer, Part::Centered);
        // As wide as the window, so that the line's own cap (a share of its container) is the window's, as it was in the tab.
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, column));
        auto& group = record.groups[PrLayoutGroup_Box];
        auto box = prLayoutBoxStyleRecord(tree, group);
        box.width = px(view.extent.x);
        group = prLayoutBoxStyleIntern(tree, &box);
        prLayoutTreeFrameSetStyle(tree, column, prLayoutStyleIntern(tree, &record));
        if (!below) popupShown(kind, column);
        return column;
    }

    // The server is lost (View::disconnected): one card in the window's middle (popupLayer), the tab dimmed behind it.
    // Still: no pulse, no motion, nothing that asks for another frame, so consecutive frames are the same while it
    // shows. The words are ui_text's disconnected_label; the card is the message_card's fill, ink and radius. A refusal
    // for the wire format (View::refusal, sync/formats.h) is the same card with its line in place of the label.
    void disconnectedCard() {
        const auto card = element(popupLayer(true), Part::MessageCard);
        // Modal within its tab, its outline held lit: the card "never blinks while the loss lasts" (AGENTS.md;
        // transcript_style disconnected_outline_still).
        modalOutline(card, look.transcriptStyle.disconnectedOutlineStill);
        auto large = textStyle(PrKitTextRole_Display, PrKitTone_Inverse, PrKitTextAlign_Center);
        large.wrap = PrKitWrap_Wrap;
        const bool refused = !view.refusal.empty();
        ink(label(card, refused ? std::string_view(view.refusal) : std::string_view(look.words.disconnected_label),
            large), look.messageCard.ink);
        view.disconnectedCard = card;
        popupShown(refused ? "refusal" : "disconnected", card);
    }

    // --- The help sheet (help_sheet.h; View::help) ------------------------------------------------------------------

    // The sheet's font at `size` px and `weight`, made once and kept while the theme's font set stays.
    PrTextFont* helpFont(float size, float weight) {
        auto& help = view.help;
        if (help.fontSet != kit->theme.fonts) {
            help.fonts.clear();
            help.fontSet = kit->theme.fonts;
        }
        const std::pair<int, int> key{int(std::lround(size * 16)), int(std::lround(weight))};
        auto found = help.fonts.find(key);
        if (found == help.fonts.end()) {
            const PrTextFont* base = kit->fonts[PrKitTextRole_Body];
            PrFontStyle face = prTextFontStyle(base);
            face.size = float(key.first) / 16;
            face.weight = float(key.second);
            const PrTextFontDesc desc{.set = kit->theme.fonts, .families = &kit->theme.ui, .familyCount = 1,
                .style = face, .locale = prTextFontLocale(base)};
            found = help.fonts.emplace(key, std::unique_ptr<PrTextFont, decltype(&prTextFontRelease)>(
                prTextFontCreate(&desc), prTextFontRelease)).first;
        }
        return found->second.get();
    }

    // The width of `text` set in the sheet's font, rounded up.
    float helpWidth(std::string_view text, float size, float weight) {
        if (!view.windowShaper && !fallbackTabShaper)
            fallbackTabShaper.reset(prTextShaperCreate(PrTextShaperBackend_Default));
        auto* shaper = view.windowShaper ? view.windowShaper : fallbackTabShaper.get();
        if (!tabLayout) tabLayout.reset(prTextLayoutCreate());
        if (!shaper) return float(text.size()) * size * 0.6f;
        const PrTextLayoutDesc desc{.text = sv(text), .font = helpFont(size, weight), .shaper = shaper};
        prTextLayoutSet(tabLayout.get(), &desc);
        return std::ceil(prTextLayoutExtent(tabLayout.get()).x);
    }

    // A box under `parent` in the sheet, styled by `make` (a flex box by default), above everything when `z`.
    PrLayoutNode helpBox(PrLayoutNode parent,
                         const std::function<void(PrLayoutBoxStyle&, PrLayoutFlexStyle&, PrLayoutDecorationStyle&)>& make,
                         int z = 0) {
        auto box = prLayoutBoxStyleDefault();
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.display = PrLayoutDisplay_Flex;
        auto flex = prLayoutFlexStyleDefault();
        auto decoration = prLayoutDecorationStyleDefault();
        make(box, flex, decoration);
        auto record = prLayoutStyleDefault();
        if (z != 0) {
            box.zIndexed = 1;
            auto effect = prLayoutEffectStyleDefault();
            effect.zIndex = z;
            record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(tree, &effect);
        }
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(tree, &flex);
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
        return prUiElement(ui, parent, 0, prLayoutStyleIntern(tree, &record), 0);
    }

    // A line of the sheet's text: its font, line height and colour. `wrap`: it breaks between words when its box is
    // narrower than it (a description in a narrow window); otherwise it stays on one line.
    PrLayoutNode helpLabel(PrLayoutNode parent, std::string_view text, float size, float weight, PrColor color,
                           bool wrap) {
        auto appearance = textStyle(PrKitTextRole_Body, kChatTone);
        appearance.wrap = PrKitWrap(wrap ? PrKitWrap_Wrap : PrKitWrap_Nowrap);
        appearance.preserve = false;
        const auto node = label(parent, text, appearance);
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
        font.font = helpFont(size, weight);
        font.letterSpacing = 0;
        font.lineHeight = prLayoutLineHeightPx(size * view.help.sheet.layout.lineHeight);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(tree, &font);
        auto colors = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
        colors.color = prColor16FromColor(color);
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(tree, &colors);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
        return node;
    }

    // The plan for this window's size and text scale (planHelp), measured again only when either or the sheet changed.
    void planHelpSheet() {
        auto& help = view.help;
        const float scale = k();
        const bool bannerLoaded = helpBannerSource(view, prKitTextures(kit)) != nullptr;
        if (help.plannedGeneration == help.sheetGeneration && help.plannedExtent.x == view.extent.x &&
                help.plannedExtent.y == view.extent.y && help.plannedK == scale && help.plannedBanner == bannerLoaded)
            return;
        const auto& s = help.sheet.layout;
        // The whole sheet fits the window when it can (at 2560x1440 Sound and Window had fallen below the fold): while
        // the plan is taller than the window the type shrinks to fit, never below min_scale of the reference type (the
        // text scale included); past that the sheet scrolls.
        const float floor =
            std::min(1.0f, s.minScale / std::max(0.01f, helpType(s, view.extent, scale).scale * scale));
        float fit = 1;
        for (int step = 0; step < 4; ++step) {
            planHelpAt(scale * fit);
            // The card stands a margin in from the window's top and bottom.
            const float room = view.extent.y - 2 * help.plan.margin;
            if (help.plan.height <= room + 0.5f || fit <= floor + 0.001f) break;
            fit = std::max(floor, fit * (room / help.plan.height) * 0.995f);
        }
        help.plannedExtent = view.extent;
        help.plannedK = scale;
        help.plannedBanner = bannerLoaded;
        help.plannedGeneration = help.sheetGeneration;
    }

    // Measure the sheet and plan it at one text scale (planHelpSheet chooses the scale).
    void planHelpAt(float scale) {
        auto& help = view.help;
        const auto& s = help.sheet.layout;
        const HelpType type = helpType(s, view.extent, scale);
        const float em = type.em;
        HelpMeasure measured;
        for (const auto& section : help.sheet.sections) {
            float texts = 0, headings = 0, pills = 0;
            std::vector<float> cells;
            for (const auto& group : section.groups) {
                headings = std::max(headings, helpWidth(group.title, type.heading, s.headingWeight));
                for (const auto& row : group.rows) {
                    float cell = 0;
                    for (std::size_t i = 0; i < row.keys.size(); ++i) {
                        const float pill = helpWidth(row.keys[i], type.key, s.keyWeight) + 2 * s.pillPaddingX * em;
                        pills = std::max(pills, pill);
                        cell += pill + (i > 0 ? s.pillGap * em : 0);
                    }
                    cells.push_back(cell);
                    texts = std::max(texts, helpWidth(row.text, type.text, s.textWeight));
                }
            }
            // A row's keys may wrap, but one key never breaks: the column holds the widest.
            const float keys = std::max(helpKeyColumn(std::move(cells)), pills);
            // A heading spans its column: the description's room makes up what the key cell leaves of it.
            measured.keyWidth.push_back(keys);
            measured.textWidth.push_back(std::max(texts, headings - keys - s.keyGap * em));
        }
        // The section titles span their columns too.
        for (std::size_t i = 0; i < help.sheet.sections.size(); ++i) {
            const float title = helpWidth(help.sheet.sections[i].title, type.section, s.sectionWeight);
            measured.textWidth[i] = std::max(measured.textWidth[i], title - measured.keyWidth[i] - s.keyGap * em);
        }
        // Each group's own key column and widest description (its heading spans its column too).
        for (const auto& section : help.sheet.sections) {
            measured.groupKeyWidth.emplace_back();
            measured.groupTextWidth.emplace_back();
            for (const auto& group : section.groups) {
                float texts = 0, pills = 0;
                std::vector<float> cells;
                for (const auto& row : group.rows) {
                    float cell = 0;
                    for (std::size_t i = 0; i < row.keys.size(); ++i) {
                        const float pill = helpWidth(row.keys[i], type.key, s.keyWeight) + 2 * s.pillPaddingX * em;
                        pills = std::max(pills, pill);
                        cell += pill + (i > 0 ? s.pillGap * em : 0);
                    }
                    cells.push_back(cell);
                    texts = std::max(texts, helpWidth(row.text, type.text, s.textWeight));
                }
                const float keys = std::max(helpKeyColumn(std::move(cells)), pills);
                const float heading = helpWidth(group.title, type.heading, s.headingWeight);
                measured.groupKeyWidth.back().push_back(keys);
                measured.groupTextWidth.back().push_back(std::max(texts, heading - keys - s.keyGap * em));
            }
        }
        if (help.sheet.banner)
            if (const PrTextureSource* banner = helpBannerSource(view, prKitTextures(kit))) {
                const auto extent = prTextureSourceDesc(banner)->extent;
                measured.banner = PrVec2{float(extent.x), float(extent.y)};
            }
        help.measured = measured;
        help.plan = planHelp(help.sheet, measured, view.extent, scale);
    }

    // One key, drawn as the transcript draws code: its text on the key fill, in a rounded box.
    void helpKey(PrLayoutNode parent, std::string_view text) {
        const auto& s = view.help.sheet.layout;
        const auto& c = view.help.sheet.colors;
        const float em = view.help.plan.type.em;
        const auto pill = helpBox(parent, [&](PrLayoutBoxStyle& box, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle& d) {
            padding(box, s.pillPaddingY * em, s.pillPaddingX * em, s.pillPaddingY * em, s.pillPaddingX * em);
            flex.shrink = 0;
            flex.alignItems = PrLayoutAlignment_Center;
            d.background = prColor16FromColor(c.keyFill);
            radius(d, s.pillRadius * em);
        });
        helpLabel(pill, text, view.help.plan.type.key, s.keyWeight, c.key, false);
    }

    // A group: its heading, then a row for each key or command, every description at the key column's right.
    void helpGroup(PrLayoutNode parent, const HelpGroup& group, float keyColumn) {
        const auto& s = view.help.sheet.layout;
        const auto& c = view.help.sheet.colors;
        const auto& plan = view.help.plan;
        const float em = plan.type.em;
        const auto box = helpBox(parent, [&](PrLayoutBoxStyle&, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            flex.direction = PrLayoutFlexDirection_Column;
            flex.rowGap = px(s.rowGap * em);
            flex.shrink = 0;
        });
        const auto heading = helpLabel(box, group.title, plan.type.heading, s.headingWeight, c.heading, true);
        {
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, heading));
            auto b = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            // The heading's gap is its own less the row gap the column puts after every child.
            b.margin[PrRectSide_Bottom] = px(std::max(0.0f, (s.headingGap - s.rowGap) * em));
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &b);
            prLayoutTreeFrameSetStyle(tree, heading, prLayoutStyleIntern(tree, &record));
        }
        const float rowHeight = plan.type.line(std::max(plan.type.text, plan.type.key), s);
        for (const auto& row : group.rows) {
            const auto line = helpBox(box, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                b.minHeight = px(rowHeight);
                flex.direction = PrLayoutFlexDirection_Row;
                flex.alignItems = PrLayoutAlignment_Center;
                flex.shrink = 0;
            });
            const auto keys = helpBox(line, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                b.width = px(keyColumn);
                b.minWidth = px(keyColumn);
                b.margin[PrRectSide_Right] = px(plan.keyGap);
                flex.direction = PrLayoutFlexDirection_Row;
                flex.wrap = PrLayoutFlexWrap_Wrap;
                flex.alignItems = PrLayoutAlignment_Center;
                flex.columnGap = px(s.pillGap * em);
                flex.rowGap = px(s.pillGap * em);
                flex.shrink = 0;
            });
            for (const auto& key : row.keys) helpKey(keys, key);
            const auto text = helpLabel(line, row.text, plan.type.text, s.textWeight, c.text, true);
            prKitPlace(kit, text, {.flex = PrKitFlex_Fill});
        }
    }

    // A section: its title over a rule, then its groups flowing down the columns the plan gave it.
    void helpSection(PrLayoutNode parent, std::size_t index) {
        const auto& sheet = view.help.sheet;
        const auto& s = sheet.layout;
        const auto& c = sheet.colors;
        const auto& plan = view.help.plan;
        const float em = plan.type.em;
        const auto& section = sheet.sections[index];
        const int columns = plan.stacked ? 1 : plan.sectionColumns[index];
        const float width = float(columns) * plan.column + float(columns - 1) * plan.columnGap;
        const auto box = helpBox(parent, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            b.width = px(width);
            flex.direction = PrLayoutFlexDirection_Column;
            flex.shrink = 0;
        });
        // A section with no title has no heading and no rule (the shipped sheet's one section).
        if (!section.title.empty()) {
            const auto head = helpBox(box, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle& d) {
                b.margin[PrRectSide_Bottom] = px(s.sectionGap * em);
                b.border[PrRectSide_Bottom] = prLayoutUnitFromPx(1);
                d.borderStyle[PrRectSide_Bottom] = PrDrawBorderStyle_Solid;
                d.borderColor[PrRectSide_Bottom] = prColor16FromColor(c.rule);
                flex.direction = PrLayoutFlexDirection_Column;
            });
            helpLabel(head, section.title, plan.type.section, s.sectionWeight, c.section, true);
        }
        const auto row = helpBox(box, [&](PrLayoutBoxStyle&, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            flex.direction = PrLayoutFlexDirection_Row;
            flex.alignItems = PrLayoutAlignment_FlexStart;
            flex.columnGap = px(plan.columnGap);
        });
        const auto& where = plan.groupColumn[index];
        for (int column = 0; column < columns; ++column) {
            const auto col = helpBox(row, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                b.width = px(plan.column);
                flex.direction = PrLayoutFlexDirection_Column;
                flex.rowGap = px(s.groupGap * em);
                flex.shrink = 0;
            });
            for (std::size_t g = 0; g < section.groups.size(); ++g)
                if (g < where.size() && where[g] == column) {
                    const auto& groups = index < plan.groupKeyColumn.size() ? plan.groupKeyColumn[index] : std::vector<float>{};
                    helpGroup(col, section.groups[g], g < groups.size() ? groups[g] : plan.keyColumn[index]);
                }
        }
    }

    // The help sheet over the whole window, the strip included: the canvas's colour edge to edge, the title and the
    // way out at the top, one line of what Nexus is, then the slash commands and the keyboard. It scrolls when it does
    // not fit. Still: nothing in it moves or asks for another frame.
    // A background layer fading across a strip of the box `size` px in from `side`, by `stops` (two: at the strip's left
    // or top, and at its right or bottom).
    static PrLayoutBackgroundLayer helpFade(PrRectSide side, float size, const PrLayoutColorStop* stops) {
        auto layer = prLayoutBackgroundLayerDefault();
        layer.kind = PrLayoutImageKind_Gradient;
        layer.gradient = prLayoutGradientDefault();
        layer.gradient.space = PrColorSpace_Srgb;
        const bool across = side == PrRectSide_Left || side == PrRectSide_Right;
        layer.gradient.angle = across ? 90.0f : 180.0f;     // to the right, or down
        layer.gradient.stopCount = 2;
        layer.gradient.stops = stops;
        layer.repeatX = layer.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
        layer.size = PrLayoutBackgroundSize_Lengths;
        layer.sizeX = across ? px(std::max(1.0f, size)) : prLayoutLengthPercent(100);
        layer.sizeY = across ? prLayoutLengthPercent(100) : px(std::max(1.0f, size));
        layer.positionX = side == PrRectSide_Right ? prLayoutLengthPercent(100) : prLayoutLengthPercent(0);
        layer.positionY = side == PrRectSide_Bottom ? prLayoutLengthPercent(100) : prLayoutLengthPercent(0);
        layer.origin = layer.clip = PrLayoutBackgroundBox_BorderBox;
        return layer;
    }

    // The banner: a box of the sheet's colour, the image over it in screen blending, so that the image's black is the
    // sheet's own colour and no box shows, then the fades over its edges, the colour coming in from each side. The image
    // keeps its ratio at the plan's height and starts at the box's left: a box narrower than it crops its right.
    PrLayoutNode helpBanner(PrLayoutNode parent, const HelpBannerPlan& b, PrColor background) {
        const PrTextureSource* source = helpBannerSource(view, prKitTextures(kit));
        const PrColor16 solid = prColor16FromColor(background);
        PrColor16 clear = solid;
        clear.a = prFloat16FromFloat(0.0f);
        // Each fade's stops, from its side inward: the sheet's colour, then nothing.
        const PrLayoutColorStop in[2] = {{.position = prLayoutLengthPercent(0), .color = solid},
                                         {.position = prLayoutLengthPercent(100), .color = clear}};
        const PrLayoutColorStop out[2] = {{.position = prLayoutLengthPercent(0), .color = clear},
                                          {.position = prLayoutLengthPercent(100), .color = solid}};
        PrLayoutBackgroundLayer layers[5];
        uint32_t count = 0;
        if (b.fadeLeft >= 1) layers[count++] = helpFade(PrRectSide_Left, b.fadeLeft, in);
        if (b.fadeRight >= 1) layers[count++] = helpFade(PrRectSide_Right, b.fadeRight, out);
        if (b.fadeTop >= 1) layers[count++] = helpFade(PrRectSide_Top, b.fadeTop, in);
        if (b.fadeBottom >= 1) layers[count++] = helpFade(PrRectSide_Bottom, b.fadeBottom, out);
        auto image = prLayoutBackgroundLayerDefault();
        image.kind = PrLayoutImageKind_Image;
        image.image = source;
        image.repeatX = image.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
        image.size = PrLayoutBackgroundSize_Lengths;
        image.sizeX = px(b.imageWidth);
        image.sizeY = px(b.height);
        image.positionX = prLayoutLengthPercent(0);
        image.positionY = prLayoutLengthPercent(0);
        image.origin = image.clip = PrLayoutBackgroundBox_BorderBox;
        image.blendMode = PrDrawBlendMode_Screen;
        layers[count++] = image;
        const auto node = helpBox(parent, [&](PrLayoutBoxStyle& box, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle& d) {
            box.width = px(b.width);
            box.minWidth = px(b.width);
            box.height = px(b.height);
            box.margin[PrRectSide_Left] = px(b.left);
            flex.shrink = 0;
            d.background = solid;
            d.backgroundLayers = prLayoutBackgroundIntern(tree, layers, count);
        });
        view.help.bannerNode = node;
        return node;
    }

    // While the sheet is closed: the banner, drawn in a box of one pixel at the window's corner, too faint to see, so
    // that the texture is made and on the device before the sheet first opens; the sheet then opens whole, banner and
    // all, in its first frame.
    void helpBannerWarm(PrLayoutNode window) {
        const PrTextureSource* source = helpBannerSource(view, prKitTextures(kit));
        if (source == nullptr) return;
        auto image = prLayoutBackgroundLayerDefault();
        image.kind = PrLayoutImageKind_Image;
        image.image = source;
        image.repeatX = image.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
        image.size = PrLayoutBackgroundSize_Cover;
        auto box = prLayoutBoxStyleDefault();
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.position = PrLayoutPosition_Fixed;
        box.inset[PrRectSide_Left] = px(0);
        box.inset[PrRectSide_Top] = px(0);
        box.inset[PrRectSide_Right] = box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
        box.width = box.height = px(1);
        auto effect = prLayoutEffectStyleDefault();
        effect.opacity = 0.002f;
        auto decoration = prLayoutDecorationStyleDefault();
        decoration.backgroundLayers = prLayoutBackgroundIntern(tree, &image, 1);
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
        record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(tree, &effect);
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(tree, &decoration);
        view.help.bannerNode = prUiElement(ui, window, prHashString(sv("help-banner-warm"), 0), prLayoutStyleIntern(tree, &record), 0);
    }

    void helpSheet(PrLayoutNode window) {
        auto& help = view.help;
        planHelpSheet();
        const auto& sheet = help.sheet;
        const auto& s = sheet.layout;
        const auto& c = sheet.colors;
        const auto& plan = help.plan;
        const float em = plan.type.em;
        // The whole window, the strip included, darkened by help.dim behind the card (Glenn, 2026-12-02: "it does 50%
        // darken the rest of the app", "so greys out everything, even tabs"). It takes no input of its own: while the
        // popup is open every input is helpInput's.
        // Placed by centreOverWholeWindow, as every modal is.
        const auto layer = helpBox(window, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle&, PrLayoutDecorationStyle& d) {
            b.overflowX = b.overflowY = PrLayoutOverflow_Hidden;
            d.background = prColor16FromColor(faded(rgb(0), help.dimDrawn = sheet.dim));
        }, 100);
        centreOverWholeWindow(layer, false);
        help.layer = layer;
        // The popup: a card in the window's middle, as wide and tall as what it holds, the margin inside it and the
        // same again around it; taller than the window allows, it scrolls inside (Glenn, 2026-12-02: "Maybe just fit
        // it in as a popup over the overlay?"). The popups' corner (message_card.radius).
        const float cardWidth = std::min(plan.width + 2 * plan.margin, view.extent.x - 2 * plan.margin);
        const auto card = helpBox(layer, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle& d) {
            b.width = px(std::max(1.0f, cardWidth));
            b.maxHeight = px(std::max(1.0f, view.extent.y - 2 * plan.margin));
            b.overflowX = b.overflowY = PrLayoutOverflow_Hidden;
            flex.direction = PrLayoutFlexDirection_Column;
            flex.shrink = 0;
            d.background = prColor16FromColor(c.background);
            radius(d, look.messageCard.radius * k());
        });
        modalOutline(card);     // full modal: the caret's thick pulsing outline
        help.card = card;
        popupShown("help", card);
        const auto scroller = helpBox(card, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            b.width = prLayoutLengthPercent(100);
            b.minHeight = px(0);
            b.overflowX = PrLayoutOverflow_Hidden;
            b.overflowY = PrLayoutOverflow_Scroll;
            b.scrollbarWidth = kNoScrollbars;
            flex.direction = PrLayoutFlexDirection_Column;
            flex.shrink = 1;
        });
        help.scroller = scroller;
        const auto content = helpBox(scroller, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            b.position = PrLayoutPosition_Relative;     // the version line's corner
            b.width = px(std::max(1.0f, cardWidth));
            padding(b, plan.margin, plan.margin, plan.margin, plan.margin);
            flex.direction = PrLayoutFlexDirection_Column;
            flex.shrink = 0;
        });
        help.content = content;
        const bool banner = plan.banner.shown && helpBannerSource(view, prKitTextures(kit)) != nullptr;
        const auto header = helpBox(content, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            b.position = PrLayoutPosition_Relative;
            if (banner) b.margin[PrRectSide_Bottom] = px(s.bannerGap * em);
            flex.direction = PrLayoutFlexDirection_Row;
            flex.alignItems = PrLayoutAlignment_Center;
            flex.justifyContent = PrLayoutAlignment_SpaceBetween;
            flex.columnGap = px(plan.columnGap);
        });
        if (banner) helpBanner(header, plan.banner, c.background);
        else helpLabel(header, sheet.title, plan.type.title, s.titleWeight, c.title, true);
        help.closeKey = kPrLayoutNodeNone;
        if (!sheet.closeKeys.empty() || !sheet.closeText.empty()) {
            // Over the banner's top right, where it has faded into the sheet; beside the title when there is none.
            const auto close = helpBox(header, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                if (banner) {
                    b.position = PrLayoutPosition_Absolute;
                    b.inset[PrRectSide_Right] = px(0);
                    b.inset[PrRectSide_Top] = px(0);
                    b.inset[PrRectSide_Left] = b.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
                }
                flex.direction = PrLayoutFlexDirection_Row;
                flex.alignItems = PrLayoutAlignment_Center;
                flex.columnGap = px(s.pillGap * em * 1.5f);
                flex.shrink = 0;
            }, banner ? 1 : 0);
            help.closeKey = close;
            for (const auto& key : sheet.closeKeys) helpKey(close, key);
            helpLabel(close, sheet.closeText, plan.type.text, s.textWeight, c.text, false);
        }
        const auto intro = helpLabel(content, sheet.intro, plan.type.intro, s.textWeight, c.intro, true);
        {
            auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, intro));
            auto b = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
            b.margin[PrRectSide_Bottom] = px(s.introGap * em);
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &b);
            prLayoutTreeFrameSetStyle(tree, intro, prLayoutStyleIntern(tree, &record));
        }
        const auto sections = helpBox(content, [&](PrLayoutBoxStyle&, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            flex.direction = plan.stacked ? PrLayoutFlexDirection_Column : PrLayoutFlexDirection_Row;
            flex.alignItems = PrLayoutAlignment_FlexStart;
            flex.columnGap = px(plan.columnGap);
            flex.rowGap = px(2 * s.groupGap * em);
        });
        for (std::size_t i = 0; i < sheet.sections.size(); ++i) helpSection(sections, i);
        if (!sheet.version.empty()) {
            // The running version (help.version_format; Glenn, 2026-12-03: "Can you please put the version in the
            // help"): small, in the text colour, in the bottom margin's right corner. Out of the flow, so no row moves.
            const float size = plan.type.text * 0.8f;
            const float line = size * s.lineHeight;
            const auto corner = helpBox(content, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                b.position = PrLayoutPosition_Absolute;
                b.inset[PrRectSide_Right] = px(plan.margin);
                b.inset[PrRectSide_Bottom] = px(std::max(0.0f, (plan.margin - line) / 2));
                b.inset[PrRectSide_Left] = b.inset[PrRectSide_Top] = prLayoutLengthAuto();
                flex.direction = PrLayoutFlexDirection_Row;
                flex.shrink = 0;
            });
            helpLabel(corner, sheet.version, size, s.textWeight, c.text, false);
        }
        // A scroll asked for before the sheet had a layout (a screenshot's), once it has one.
        if (help.scrollTo) {
            PrLayoutScrollInfo info{};
            if (prLayoutNodeScrollInfo(tree, scroller, &info) && info.portExtent.y.raw > 0) {
                auto target = info.offset;
                target.y = prLayoutUnitFromPx(std::clamp(*help.scrollTo, prLayoutUnitToPx(info.range.top),
                    prLayoutUnitToPx(info.range.bottom)));
                prLayoutNodeSetScroll(tree, scroller, target);
                help.scrollTo.reset();
            }
        }
    }

    void page(PrLayoutNode window, bool composing) {
        popupParent_ = window;
        view.disconnectedCard = kPrLayoutNodeNone;
        view.popups.clear();
        modalLayers_.clear();
        view.conversation = kPrLayoutNodeNone;
        view.goalBox = kPrLayoutNodeNone;
        view.controls.clear();
        updateApplication(); // A shortcut or the strip may have selected another tab this round.
        const auto& panels = view.windowApp.panels;
        if (std::find(panels.begin(), panels.end(), Panel::Board) == panels.end()) {
            view.boardBox = kPrLayoutNodeNone;
            if (view.board)
                view.board->hidden();
        }
        if (std::find(panels.begin(), panels.end(), Panel::Transcript) == panels.end() && view.shown != ~std::size_t(0)) {
            leaveTranscript();
            view.shown = ~std::size_t(0);
            view.transcript = kPrLayoutNodeNone;
        }
        if (std::find(panels.begin(), panels.end(), Panel::Prompt) == panels.end())
            promptGone();
        if (std::find(panels.begin(), panels.end(), Panel::Terminal) == panels.end())
            view.terminalShown = ~std::size_t(0);
        if (view.selectorVisible() || asking || (view.serverChoice && view.serverChoice->asking()) ||
                view.accounts.dialog != AccountMenuView::Dialog::None) {
            view.selection.clear();
            pickerInput = true;
        }
        // The "Disconnected" card holds its tab (disconnectedHolds): the prompt is built as it was, its text kept, but
        // takes nothing, sends nothing and has no focus, so no caret is drawn; nothing stays selected.
        if (disconnectedHolds(view)) {
            view.selection.clear();
            pickerInput = true;
            if (view.prompt != kPrLayoutNodeNone && prUiFocus(ui) == view.prompt) prUiSetFocus(ui, kPrLayoutNodeNone);
        }
        // The help sheet covers the whole window and takes every input (helpInput): the prompt keeps its text and has
        // no focus, so no caret is drawn; nothing stays selected; the dashboard holds the page it drew.
        if (view.help.open) {
            view.selection.clear();
            pickerInput = true;
            if (view.prompt != kPrLayoutNodeNone && prUiFocus(ui) == view.prompt) prUiSetFocus(ui, kPrLayoutNodeNone);
        }
        if (view.board) view.board->hold(disconnectedHolds(view) || view.help.open);
        if (view.windowApp.surface.items && !asking) window = element(window, Part::AIPanels);
        for (const auto panel : panels) {
            switch (panel) {
                case Panel::Board: sprint(window); break;
                case Panel::Find: findBar(window); break;
                case Panel::Terminal: terminal(window, model.tab(model.active())); break;
                case Panel::Spacer: prKitPlace(kit, prKitBox(kit, window, {}, {}), {.flex = PrKitFlex_Fill}); break;
                case Panel::Transcript: transcript(window); goalOverlay(); break;
                case Panel::Prompt: {
                    // Files dropped on the window become attachments above the prompt (View::dropFiles).
                    if (view.dropFiles && !pickerInput) (void)prUiIsDropTarget(ui, window, kPrUiPayloadKindSystem);
                    if (const auto* dropped = view.dropFiles && !pickerInput ? prUiDropped(ui, window) : nullptr;
                            dropped && dropped->kind == kPrUiPayloadKindSystem) {
                        if (dropped->forms & PrAppDataFormFlag_Files) view.dropFiles(dropped->drop);
                        // Text dropped from anywhere goes in as a paste does (pasteAsQuote).
                        else if ((dropped->forms & PrAppDataFormFlag_Text) && view.dropText) view.dropText(dropped->drop);
                    }
                    prompt(element(window, Part::Footer), composing);
                    break;
                }
                case Panel::LimitChoice: limitPanel(window); break;
                case Panel::Account: accountPanel(window); break;
                case Panel::Native: {
                    const auto& tab = model.tab(model.active());
                    auto type = view.windowApp.types.find(tab.type);
                    if (type != view.windowApp.types.end()) {
                        auto draw = view.nativeTabs.find(type->second.native);
                        if (draw != view.nativeTabs.end()) {
                            const PrLayoutNode field = draw->second(kit, window, model, asking == nullptr);
                            if (field != kPrLayoutNodeNone) view.textFields.push_back(field);
                            break;
                        }
                    }
                    caption(element(window, Part::ReplyRow), look.words.renderer_unavailable,
                        textStyle(PrKitTextRole_Body, kNoticeTone));
                    break;
                }
                case Panel::TextArea:
                    view.textFields.push_back(drawTabTextArea(kit, window, model, asking == nullptr));
                    break;
                case Panel::Label:
                    caption(element(window, Part::ReplyRow), view.windowApp.label, textStyle(PrKitTextRole_Body, kChatTone));
                    break;
                case Panel::ServiceReply: {
                    const auto& tab = model.tab(model.active());
                    const auto type = view.windowApp.types.find(tab.type);
                    if (type == view.windowApp.types.end()) break;
                    for (std::size_t i = 0; i < model.tab_count(); ++i) {
                        const auto& service = model.tab(i);
                        if (service.kind == TabKind::AI && service.name == type->second.service &&
                                !service.transcript.empty()) {
                            const auto& result = service.transcript.back();
                            if (result.kind == EntryKind::AI || (result.kind == EntryKind::Notice && look.transcriptStyle.showsNotice(result.text)))
                                caption(element(window, Part::ReplyRow), result.text, textStyle(PrKitTextRole_Body,
                                    static_cast<PrKitTone>(result.kind == EntryKind::Notice ? kNoticeTone : kChatTone)));
                            break;
                        }
                    }
                    break;
                }
                case Panel::Status:
                    if (view.connecting)
                        connectingMessage(element(window, Part::Footer));
                    else
                        caption(element(window, Part::Footer), view.status,
                            textStyle(PrKitTextRole_BodySmall, kStatusTone, PrKitTextAlign_Center));
                    // Where the window asks for its server (iOS), the way to change it, under the line that says how
                    // the link to it goes.
                    if (view.serverChoice != nullptr && !view.serverChoice->current().empty()) {
                        const auto button = prKitButton(kit, element(window, Part::Footer),
                            {.key = prHashString(sv("change-server"), 0), .text = sv(look.words.change_server)}, {});
                        if (asking == nullptr && !view.serverChoice->asking() && prKitActivated(kit, button))
                            view.serverChoice->change();
                    }
                    break;
                case Panel::Menu: phoneMenu(window); break;
                case Panel::Back: phoneBack(window); break;
            }
        }
        if (!view.extensionProblem.empty() && model.tab_count() && model.tab(model.active()).kind == TabKind::Extension)
            caption(element(window, Part::ReplyRow), view.extensionProblem, textStyle(PrKitTextRole_BodySmall, kNoticeTone));
        // A refusal shows before any tab exists too: a window refused at launch has never heard a tab list.
        const bool covers = model.tab_count() && sync::disconnectCovers(model.tab(model.active()).kind);
        if ((view.disconnected && covers) || (!view.refusal.empty() && (covers || !model.tab_count())))
            disconnectedCard();
    }

    // Reuse the shaping scratch space while measuring the titles of a newly arrived tab group.
    std::unique_ptr<PrTextLayout, decltype(&prTextLayoutDestroy)> tabLayout{nullptr, prTextLayoutDestroy};
    std::unique_ptr<PrTextShaper, decltype(&prTextShaperDestroy)> fallbackTabShaper{nullptr, prTextShaperDestroy};
    // The rows of no height that size a long table's columns in its pieces (markdownTable): the find bar lights no
    // match in them.
    std::vector<PrLayoutNode> tableSizers{};

};

} // namespace

PrKitTheme windowTheme(PrFontSet* fonts, bool overlay, int steps, float opacity, const MessageCardStyle& card,
                       const TranscriptStyle& transcript, const TabStyle& tabs, const PromptStyle& prompt,
                       const UiMetrics& ui, const UiColors& colors, const UiFonts& families) {
    const float k = ui.scale(steps);
    PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, fonts);
    if (!families.ui.empty()) theme.ui.name = sv(families.ui);
    if (!families.mono.empty()) theme.mono.name = sv(families.mono);
    // The palette is public, but which slot each widget draws with (the tab strip bg1, a hovered tab bg2, the strip's
    // rule line2) is read from the kit's source, not documented: Prax has no public per-widget colours (a request).
    PrKitPalette& p = theme.palette;
    p.bg0 = overlay ? faded(rgb(colors.background), opacity) : rgb(colors.background);   // the canvas
    p.bg1 = faded(rgb(tabs.fill), tabs.opacity);            // the tab strip
    p.bg2 = rgb(colors.control_hover);                                                    // a tab under the pointer
    p.line2 = rgb(colors.control_divider);                                                   // the strip's rule
    // These tones are used by the fork's transcript and status labels. Keep the palette for controls
    // and the inverse ink of the sign-in card independent of the conversation.
    p.axisX = rgb(transcript.ink);
    p.axisW = rgb(transcript.personInk);
    p.axisY = rgb(transcript.noticeInk);
    p.axisZ = rgb(transcript.statusInk);
    p.textInverse = rgb(card.ink);
    p.text1 = rgb(colors.control_ink);
    p.text3 = rgb(colors.control_muted_ink);
    p.text4 = rgb(colors.control_faint_ink);
    p.text2 = rgb(prompt.ink);
    p.textSelection = rgb(prompt.selection);
    // Explicit palette overrides are last, including alpha; the named surface settings above are the defaults.
    const auto overrideColor = [&](const char* key, PrColor& slot) {
        if (const auto found = colors.palette.find(key); found != colors.palette.end()) {
            slot = rgb(found->second >> 8);
            slot.a = float(found->second & 255) / 255;
        }
    };
    overrideColor("accent", p.accent);
    overrideColor("accentWeak", p.accentWeak);
    overrideColor("textSelection", p.textSelection);
    overrideColor("accentText", p.accentText);
    overrideColor("accentHover", p.accentHover);
    overrideColor("accentPress", p.accentPress);
    overrideColor("success", p.success);
    overrideColor("warning", p.warning);
    overrideColor("danger", p.danger);
    overrideColor("bg0", p.bg0);
    overrideColor("bg1", p.bg1);
    overrideColor("bg2", p.bg2);
    overrideColor("bg3", p.bg3);
    overrideColor("bg4", p.bg4);
    overrideColor("bgViewport", p.bgViewport);
    overrideColor("line1", p.line1);
    overrideColor("line2", p.line2);
    overrideColor("line3", p.line3);
    overrideColor("text1", p.text1);
    overrideColor("text2", p.text2);
    overrideColor("text3", p.text3);
    overrideColor("text4", p.text4);
    overrideColor("textInverse", p.textInverse);
    overrideColor("hudFill", p.hudFill);
    overrideColor("hudBorder", p.hudBorder);
    overrideColor("axisX", p.axisX);
    overrideColor("axisY", p.axisY);
    overrideColor("axisZ", p.axisZ);
    overrideColor("axisW", p.axisW);
    auto type = [&](PrKitTextRole role, float size, float lineHeight, bool mono = false) {
        PrKitType& t = theme.types[role];
        t.mono = mono;
        t.italic = false;
        t.size = size * k;
        t.weight = ui.normal_weight;
        t.lineHeight = lineHeight * k;
        t.letterSpacing = ui.letter_spacing;
    };
    type(PrKitTextRole_BodyItalic, ui.body_size, ui.line_pitch);
    theme.types[PrKitTextRole_BodyItalic].italic = true;
    type(PrKitTextRole_Title, ui.title_scale * ui.body_size, ui.title_scale * ui.line_pitch);
    type(PrKitTextRole_Heading, ui.heading_scale * ui.body_size, ui.heading_scale * ui.line_pitch);
    theme.types[PrKitTextRole_Title].weight = theme.types[PrKitTextRole_Heading].weight = ui.heading_weight;
    type(PrKitTextRole_Display, card.textSize, ui.display_line_height * card.textSize);
    type(PrKitTextRole_Body, ui.body_size, ui.line_pitch);                 // transcript, prompt, tabs
    type(kSelectedTabRole, ui.body_size, ui.line_pitch);
    theme.types[kSelectedTabRole].weight = tabs.selectedWeight;
    type(kTabRole, ui.body_size, ui.line_pitch);
    theme.types[kTabRole].weight = tabs.weight;
    type(kAccountRole, ui.body_size, ui.line_pitch);
    theme.types[kAccountRole].weight = card.unselectedWeight;
    type(PrKitTextRole_Strong, ui.body_size, ui.line_pitch);
    theme.types[PrKitTextRole_Strong].weight = static_cast<float>(static_cast<int>(card.emailWeight));
    type(PrKitTextRole_BodySmall, ui.label_size, ui.small_line_height * ui.label_size);    // the notice when there are no AIs
    type(PrKitTextRole_Meta, ui.meta_size, ui.meta_line_height * ui.meta_size);           // "queued"
    type(PrKitTextRole_Mono, ui.tool_size, ui.tool_pitch, true);           // a tool line
    return theme;
}

namespace {

// The styles as the policy gives them, at what this screen asks for. The prompt and the column take the share of the
// prompt width this form factor takes (promptWidthFor). On phones and tablets the AI's replies and the person's messages take
// the column's whole width (View::fullWidthMessages); a desktop keeps the policy's shares (reply_width, two thirds;
// person_bubble_max_percent, a half).
PromptStyle askedPromptOf(const View& view) {
    PromptStyle prompt = view.windowApp.surface.prompt;
    prompt.width = promptWidthFor(view, view.extent.x);
    return prompt;
}
TranscriptStyle askedTranscriptOf(const View& view) {
    TranscriptStyle transcript = view.windowApp.transcriptStyle;
    if (view.fullWidthMessages()) transcript.replyWidth = 100;
    return transcript;
}
UiMetrics askedUiOf(const View& view) {
    UiMetrics ui = view.windowApp.surface.ui;
    if (view.fullWidthMessages()) ui.person_bubble_max_percent = 100;
    return ui;
}

} // namespace

bool beginWindowFrame(View& view, PrKit* kit, PrFontSet* fonts) {
    ++view.frameSerial;
    Look& look = *view.look;
    const auto& surface = view.windowApp.surface;
    if (view.board) {
        view.board->setScrollStyle(surface.scroll);
        view.board->setBackgroundUpdates(surface.flags.dashboard_background_updates);
        view.board->setRetrySeconds(surface.ui.dashboard_retry_seconds);
    }
    // The phone's list under the finger moves by the same ui_scroll as the board (finger_scroll.h).
    view.menuScroll.tuning = surface.scroll;
    const UiMetrics askedMetrics = askedUiOf(view);
    const bool uiChanged = look.ui != askedMetrics || look.colors != surface.colors || look.words != surface.words || look.fonts != surface.fonts || look.flags != surface.flags;
    const bool scaleChanged = look.textSteps != view.askedTextSteps || look.ui != askedMetrics;
    const bool opacityChanged = look.overlay && look.overlayOpacity != view.windowApp.overlayOpacity;
    const PromptStyle askedPrompt = askedPromptOf(view);
    const TranscriptStyle askedTranscript = askedTranscriptOf(view);
    const bool cardChanged = look.messageCard != view.windowApp.messageCard || look.tabs != view.windowApp.surface.tabs || look.prompt != askedPrompt;
    const bool transcriptChanged = look.transcriptStyle != askedTranscript;
    if (!scaleChanged && !opacityChanged && !cardChanged && !transcriptChanged && !uiChanged) return false;
    if (scaleChanged || cardChanged || look.fonts != surface.fonts) {
        view.tabWidths.clear();
        view.accountMeasure.title.clear();
    }
    if (opacityChanged || cardChanged || transcriptChanged || uiChanged) {
        if (uiChanged || transcriptChanged) {
            view.items.clear();
            view.tableWholeWords.clear();   // kept by the fonts' addresses, which a new set of fonts may reuse
            view.findStale = true;  // what the find bar searches is what the transcript shows
        }
        look.ui = askedMetrics;
        look.colors = surface.colors;
        look.words = surface.words;
        if (look.fonts != surface.fonts) { view.clockFont.reset(); view.connectingFont.reset(); }
        look.fonts = surface.fonts;
        look.flags = surface.flags;
        if (look.transcriptStyle.showNotices != askedTranscript.showNotices ||
            look.transcriptStyle.hiddenNoticeFragments != askedTranscript.hiddenNoticeFragments ||
            look.transcriptStyle.hiddenToolPrefixes != askedTranscript.hiddenToolPrefixes ||
            look.transcriptStyle.hideModeKinds != askedTranscript.hideModeKinds ||
            look.transcriptStyle.hideModeFoldsPeerTalk != askedTranscript.hideModeFoldsPeerTalk ||
            look.transcriptStyle.hideModeNoticeFragments != askedTranscript.hideModeNoticeFragments ||
            look.transcriptStyle.showTools != askedTranscript.showTools ||
            look.transcriptStyle.codeSizeOffset != askedTranscript.codeSizeOffset ||
            look.transcriptStyle.listItemGapLines != askedTranscript.listItemGapLines ||
            look.transcriptStyle.headingGapLines != askedTranscript.headingGapLines ||
            look.transcriptStyle.leadGapLines != askedTranscript.leadGapLines ||
            look.transcriptStyle.listGap != askedTranscript.listGap ||
            look.transcriptStyle.replyWidth != askedTranscript.replyWidth ||
            look.prompt.width != askedPrompt.width) {
            view.items.clear();
            view.hiddenItems.clear();
        }
        look.transcriptStyle = askedTranscript;
        look.messageCard = view.windowApp.messageCard;
        look.tabs = view.windowApp.surface.tabs;
        look.prompt = askedPrompt;
        if (opacityChanged) look.overlayOpacity = view.windowApp.overlayOpacity;
        prUiForget(kit->ui, &look);
    }
    look.textSteps = view.askedTextSteps;
    PrKitTheme theme = windowTheme(fonts, look.overlay, look.textSteps, look.overlayOpacity, look.messageCard, look.transcriptStyle, look.tabs, look.prompt, look.ui, look.colors, look.fonts);
    prKitSetTheme(kit, &theme);
    if (!scaleChanged && !uiChanged) return true;
    if (view.terminals != nullptr) {
        view.terminals->setFontFamily(look.fonts.mono);
        view.terminals->setTextScale(look.ui.scale(look.textSteps) * look.ui.terminal_size / style::kTerminalSize);
    }
    if (view.board != nullptr)
        view.board->setTextScale(look.ui.scale(look.textSteps));
    if (view.scaled)
        view.scaled();
    return true;
}

namespace {

// `n` with a comma between each group of three digits: 1048576 is "1,048,576".
std::string grouped(std::size_t n) {
    std::string digits = std::to_string(n);
    std::string out;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i != 0 && (digits.size() - i) % 3 == 0) {
            out += ',';
        }
        out += digits[i];
    }
    return out;
}

} // namespace

std::string cutLine(std::size_t given, std::size_t kept) {
    return uiFormat(UiText{}.cut_prompt, {{"omitted", grouped(given - kept)}, {"given", grouped(given)}});
}

std::size_t promptRoom(const View& view, PrUi* ui) {
    const Model& model = *view.model;
    if (model.tab_count() == 0 || model.tab(model.active()).kind != TabKind::AI) {
        return 0;
    }
    const std::size_t used = model.tab(model.active()).draft.size();
    std::size_t selected = 0;
    if (ui != nullptr && view.prompt != kPrLayoutNodeNone) {
        const PrUiTextSelection s = prUiTextEditSelection(ui, view.prompt);
        const auto shown = showPrompt(model.tab(model.active()).draft);
        const std::size_t from = std::min<std::size_t>(shown.toDraft(std::min(s.anchor, s.caret)), used);
        const std::size_t to = std::min<std::size_t>(shown.toDraft(std::max(s.anchor, s.caret)), used);
        selected = to - from;
    }
    const std::size_t left = used - selected;
    return left < kPromptBytes ? kPromptBytes - left : 0;
}

void promptCut(View& view, std::size_t given, std::size_t kept, bool coming) {
    const Model& model = *view.model;
    if (model.tab_count() == 0) {
        return;
    }
    const Tab& tab = model.tab(model.active());
    view.cut = uiFormat(view.look->words.cut_prompt, {{"omitted", grouped(given - kept)}, {"given", grouped(given)}});
    view.cutTab = tab.id;
    view.cutDraft = tab.draft;
    view.cutComing = coming;
    view.cutFollow = true;
}

PrStringView cutText(PrStringView text, std::size_t room) {
    if (text.size <= room) {
        return text;
    }
    std::size_t end = room;
    // Back off continuation bytes (10xxxxxx) so the cut falls before a character's first byte.
    while (end > 0 && (static_cast<unsigned char>(text.data[end]) & 0xC0) == 0x80) {
        --end;
    }
    return PrStringView{text.data, end};
}

bool windowWantsFrame(const View& view) {
    return view.look->ui != askedUiOf(view) || view.look->colors != view.windowApp.surface.colors ||
           view.look->words != view.windowApp.surface.words || view.look->fonts != view.windowApp.surface.fonts ||
           view.look->prompt != askedPromptOf(view) || view.look->tabs != view.windowApp.surface.tabs || view.look->transcriptStyle != askedTranscriptOf(view) ||
           view.look->messageCard != view.windowApp.messageCard || view.look->textSteps != view.askedTextSteps ||
           (view.look->overlay && view.look->overlayOpacity != view.windowApp.overlayOpacity) || view.breathing || view.energyAnimating || view.cutComing ||
           (view.phoneMenu && (view.menuScroll.moving() || view.menuScroll.dragging())) || view.phoneTitleFitting ||
           // The speech's words and its end arrive from another thread, read each frame: frames go on while it is under way.
           (view.voice && (view.voice->listening || view.voice->asking || view.voice->speaking));
}

// Forward margin drags through the native editor so its UTF-8 selection, clipboard and editing agree.
std::vector<std::string> selectedReplyParts(View& view, size_t entry) {
    const Tab& tab = view.model->tab(view.model->active());
    const std::string* source = nullptr;
    if (entry < tab.transcript.size() && tab.transcript[entry].kind == EntryKind::AI)
        source = &tab.transcript[entry].text;
    else if (entry == tab.transcript.size() && view.growing) source = view.growing(tab.id);
    std::string shownGrowing;     // the growing text as drawn: a link still arriving at its end waits
    if (entry == tab.transcript.size() && source) {
        shownGrowing = source->substr(0, chatShownWhileGrowing(*source));
        source = &shownGrowing;
    }
    // An item that draws more than its first entry (joinedReply): the text it draws, so the parts are its parts.
    std::string joined;
    const auto& all = view.hideMode ? view.hiddenItems : view.items;
    if (entry < tab.transcript.size() && source && tab.id < all.size()) {
        const TranscriptItems& items = all[tab.id];
        const auto at = std::lower_bound(items.first.begin(), items.first.end(), std::uint32_t(entry));
        if (at != items.first.end() && *at == entry && items.generation == tab.transcriptGeneration) {
            const auto i = std::size_t(at - items.first.begin());
            const std::string* growing = view.growing ? view.growing(tab.id) : nullptr;
            const bool withGrowing = growing && !growing->empty() && view.growingContinues &&
                view.growingContinues(tab.id) && i + 1 == items.first.size() && items.entries == tab.transcript.size() &&
                items.pieces[i].count == 1 && items.pieces[i].to.paragraph == ~0u;
            if (items.count[i] > 1 || withGrowing) {
                joined = joinedReply(tab, entry, items.count[i], withGrowing ? growing : nullptr);
                if (withGrowing) joined.resize(std::max(chatShownWhileGrowing(joined), joined.size() - growing->size()));
                source = &joined;
            }
        }
    }
    if (!source || source->empty()) return {};
    if (!view.look->transcriptStyle.markdown) return {*source};
    std::vector<std::string> result;
    const bool cost = isCostReport(*source);
    const auto report = cost ? costReportBlocks(*source) : ChatMarkdown{};
    for (const auto& block : cost ? report : view.markdown.get(*source, answersUsage(tab, entry))) {
        // The item's text alone, as the selection highlights it (message() selects a list item's text, not its marker).
        std::string text;
        if (!block.tableRows.empty()) text = chatTableMarkdown(block);   // the table as Markdown, its formatting kept
        for (const auto& run : block.runs) text += run.text;
        if (block.codeBlock) while (text.ends_with('\n')) text.pop_back();   // a code block's lines, as Command-C copies them
        result.push_back(std::move(text));
    }
    return result;
}

const PromptShown& promptShownOf(View& view, const std::string& draft) {
    if (view.promptShown.texts.empty() || view.promptShownDraft != draft) {
        view.promptShown = showPrompt(draft);
        view.promptShownDraft = draft;
    }
    return view.promptShown;
}

void quoteIntoPrompt(View& view, PrUi* ui, std::string_view text, bool atCaret) {
    Model& model = *view.model;
    if (!model.tab_count()) return;
    const auto active = model.active();
    if (model.tab(active).kind != TabKind::AI) return;
    PrLayoutTree* tree = ui ? prUiTree(ui) : nullptr;
    const std::string& draft = model.tab(active).draft;
    std::size_t at = draft.size();
    if (atCaret && tree && view.prompt != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.prompt) &&
            view.prompted == model.tab(active).id)
        at = std::min<std::size_t>(promptShownOf(view, draft).toDraft(prUiTextEditSelection(ui, view.prompt).caret),
                                   draft.size());
    auto quote = quoteForPrompt(text, std::string_view(draft).substr(0, at));
    view.promptDismissed = false;
    if (quote.empty()) return;
    const std::size_t room = draft.size() < kPromptBytes ? kPromptBytes - draft.size() : 0;
    if (quote.size() > room) {
        const auto kept = cutText(PrStringView{quote.data(), quote.size()}, room);
        promptCut(view, quote.size(), kept.size, false);
        quote.resize(kept.size);
    }
    std::size_t after = at;
    model.insert_text(active, at, quote, &after);
    view.promptCaret = static_cast<uint32_t>(after);
    view.prompted = ~std::size_t(0);
    if (ui && tree && view.prompt != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.prompt))
        prUiSetFocus(ui, view.prompt);
}

std::optional<std::string_view> plainPastedLink(const View& view, std::string_view text) {
    if (!view.windowApp.surface.flags.paste_link_plain) return std::nullopt;
    constexpr std::string_view space = " \t\r\n";
    const auto first = text.find_first_not_of(space);
    if (first == std::string_view::npos) return std::nullopt;
    const std::string_view link = text.substr(first, text.find_last_not_of(space) - first + 1);
    if (link.find_first_of("\r\n") != std::string_view::npos) return std::nullopt;
    const auto links = chatLinks(link, false);
    if (links.size() != 1 || links.front().start != 0 || links.front().end != link.size()) return std::nullopt;
    return link;
}

bool pasteAsQuote(View& view, PrUi* ui, std::string_view text) {
    if (!view.windowApp.surface.flags.paste_as_quote || !view.model || !view.model->tab_count() ||
            view.model->tab(view.model->active()).kind != TabKind::AI || plainPastedLink(view, text))
        return false;
    std::string_view first = text;
    while (!first.empty() && (first.front() == '\n' || first.front() == '\r')) first.remove_prefix(1);
    if (first.starts_with('>') || quoteForPrompt(text, {}).empty()) return false;
    quoteIntoPrompt(view, ui, text, true);
    return true;
}

bool routePromptHistory(View& view, PrUi* ui, const PrAppEvent& event) {
    if (event.kind != PrAppEventKind_KeyDown || !ui || !view.model || !view.model->tab_count()) return false;
    Model& model = *view.model;
    const auto active = model.active();
    const Tab& tab = model.tab(active);
    auto& history = view.promptHistory;
    const auto& surface = view.windowApp.surface;
    if (tab.kind != TabKind::AI || !surface.flags.prompt_history) {
        history.end();
        return false;
    }
    PrLayoutTree* tree = prUiTree(ui);
    const bool focused = view.prompt != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.prompt) &&
        prUiFocus(ui) == view.prompt;
    if (!focused || view.find.open || view.selectorVisible() || view.accountPicker || !view.choiceKind.empty() ||
            view.sessionMenu.gesture.open() || view.accounts.gesture.open() || view.menuShown || view.modal ||
            prUiTextEditIsComposing(ui, view.prompt))
        return false;
    const auto& draft = tab.draft;
    const auto selection = prUiTextEditSelection(ui, view.prompt);
    const auto end = promptShownOf(view, draft).text.size();
    // A draft this round has not shown yet (a recall a moment ago) comes back with the caret at its end.
    const bool caretAtEnd = view.prompted != tab.id || (selection.anchor == selection.caret && selection.caret == end);
    const PromptHistory::Place at{tab.id, view.promptSession(tab), draft, caretAtEnd};
    const auto modifiers = PrAppModifierFlags(event.modifiers & ~PrAppModifierFlag_CapsLock);
    const auto is = [&](const std::string& name) {
        PrAppKey k{};
        PrAppModifierFlags m{};
        return !name.empty() && uiChord(name, k, m) && k == event.keyboard.key && m == modifiers;
    };
    // Escape ends a browse, the text staying the person's draft, and goes on to what it does (hides the overlay).
    if (is(surface.keys.dismiss)) {
        history.end();
        return false;
    }
    const bool older = is(surface.keys.history_previous);
    if (!older && !is(surface.keys.history_next)) {
        history.observe(at);
        return false;
    }
    // A held key steps on the OS's repeat ("with repeat"), unless ui_flags prompt_history_repeat is off: then a repeat
    // is taken while browsing and steps nothing, and passes to the text area otherwise.
    if (event.keyboard.repeat && !surface.flags.prompt_history_repeat) {
        history.observe(at);
        return history.browsing();
    }
    auto step = history.key(older ? PromptHistory::Key::Older : PromptHistory::Key::Newer, at, view.promptCommands.entries(tab, at.session));
    if (step.changed) {
        // The text shows in this frame, the caret at its end (the build takes the draft back as quoteIntoPrompt's does).
        // No cue: a step plays nothing, and a press that changes nothing changes nothing.
        model.set_draft(active, std::move(step.draft));
        view.promptCaret = static_cast<uint32_t>(model.tab(active).draft.size());
        view.prompted = ~std::size_t(0);
        prUiRequestFrame(ui);
    }
    return step.taken;
}

bool routePromptPointer(View& view, PrUi* ui, const PrAppEvent& event) {
    const bool down = event.kind == PrAppEventKind_PointerDown && event.pointer.button == 0;
    if (down || event.kind == PrAppEventKind_PointerCancel) {
        view.promptPointerDown = false;
        view.marginAnchor.reset();
    }
    if (!down && !(view.promptPointerDown && (event.kind == PrAppEventKind_PointerMove ||
            event.kind == PrAppEventKind_PointerUp))) return false;
    if (event.kind == PrAppEventKind_PointerUp) view.promptPointerDown = false;
    if (!ui) return false;
    auto* tree = prUiTree(ui);
    const auto edit = view.prompt;
    if (!prLayoutNodeIsValid(tree, edit) || !prLayoutNodeIsValid(tree, view.promptBox)) return false;
    const auto coords = PrLayoutCoordinates_Viewport;
    const auto panel = prLayoutRectToPx(prLayoutNodeBounds(tree, view.promptBox, coords));
    const auto p = event.pointer.position;
    if (down) {
        const auto selected = prUiTextEditSelection(ui, edit);
        if (selected.anchor != selected.caret && !(event.modifiers & PrAppModifierFlag_Shift))
            prUiTextEditSetSelection(ui, edit, {selected.caret, selected.caret});
        if (p.x < panel.left || p.x >= panel.right || p.y < panel.top || p.y >= panel.bottom) return false;
        // The phone prompt's microphone is a button in the box: its press is its own, not the text's margin.
        if (view.promptMic != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.promptMic)) {
            const auto mic = prLayoutRectToPx(prLayoutNodeBounds(tree, view.promptMic, coords));
            if (p.x >= mic.left && p.x < mic.right && p.y >= mic.top && p.y < mic.bottom) return false;
        }
        view.promptPointerDown = true;
    }
    const auto field = prLayoutRectToPx(prLayoutNodeBounds(tree, edit, coords));
    if (field.right - field.left < 2 || field.bottom - field.top < 2) return false;
    PrLayoutNode leaf = kPrLayoutNodeNone;
    textNodes(tree, edit, [&](PrLayoutNode node) { if (!leaf) leaf = node; });
    if (!leaf || prUiTextEditIsComposing(ui, edit)) return false;
    PrLayoutRect first{}, last{};
    if (!prLayoutNodeTextCaret(tree, leaf, 0, PrLayoutTextAffinity_Downstream, coords, &first) ||
        !prLayoutNodeTextCaret(tree, leaf, uint32_t(prLayoutNodeText(tree, leaf).size),
                               PrLayoutTextAffinity_Upstream, coords, &last)) return false;
    auto q = p;
    const auto start = prLayoutRectToPx(first), end = prLayoutRectToPx(last);
    if (p.y < start.top) q = {start.left, (start.top + start.bottom) / 2};
    else if (p.y >= end.bottom) q = {end.left, (end.top + end.bottom) / 2};
    q.x = std::clamp(q.x, field.left + 0.5f, field.right - 0.5f);
    q.y = std::clamp(q.y, field.top + 0.5f, field.bottom - 0.5f);
    if ((down && (q.x != p.x || q.y != p.y)) || view.marginAnchor) {
        uint32_t offset = 0;
        if (p.y >= end.bottom) offset = uint32_t(prLayoutNodeText(tree, leaf).size);
        else if (p.y >= start.top) {
            PrLayoutTextPosition hit{};
            if (prLayoutTextPositionFromPoint(tree, edit, {prLayoutUnitFromPx(q.x), prLayoutUnitFromPx(q.y)}, &hit))
                offset = hit.offset;
        }
        if (down) {
            view.marginAnchor = (event.modifiers & PrAppModifierFlag_Shift) ?
                prUiTextEditSelection(ui, edit).anchor : offset;
            prUiSetFocus(ui, edit);
        }
        prUiTextEditSetSelection(ui, edit, {*view.marginAnchor, offset});
        if (!view.promptPointerDown) view.marginAnchor.reset();
        prUiRequestFrame(ui);
        return true;
    }
    if (q.x == p.x && q.y == p.y) return false;
    auto redirected = event;
    redirected.pointer.position = q;
    prUiPushEvent(ui, kPrUiViewportMain, &redirected);
    return true;
}

bool openModalCard(View& view, std::string id, std::uint64_t subject, std::map<std::string, std::string> fields) {
    if (!view.model || !view.model->tab_count() || !view.windowApp.surface.modals.count(id)) return false;
    // The window's own dialogs (the server, secret and vault modals) are opened by the window alone, never as a question.
    const std::string& action = view.windowApp.surface.modals.at(id).action;
    if (std::any_of(std::begin(kWindowModalActions), std::end(kWindowModalActions),
            [&](const char* own) { return action == own; }))
        return false;
    const bool cue = view.windowApp.surface.modals.at(id).openCue && view.windowApp.surface.modalOpenChirp.gain > 0;
    view.modal = View::ModalAsk{std::move(id), view.model->tab(view.model->active()).id, subject, std::move(fields)};
    if (cue) view.chirp(view.windowApp.surface.modalOpenChirp);     // open_cue: the question shows with sounds.modal_open
    return true;
}

void modalCue(View& view, bool accept, std::string_view acceptCue) {
    const auto& s = view.windowApp.surface;
    view.chirp(!accept ? s.cancelChirp : acceptCue == "select" ? s.selectChirp : s.confirmChirp);
}

void answerModal(View& view, bool yes, bool cue) {
    if (!view.modal) return;
    const View::ModalAsk ask = std::move(*view.modal);
    view.modal.reset();
    const auto& modals = view.windowApp.surface.modals;
    const auto it = modals.find(ask.id);
    // The modals' one pair of cues, but an action that plays its own (own_cue) plays it instead of the accept cue.
    // ... and a modal whose declaration says cancel_cue false leaves quietly on no (Glenn, 2026-12-04: "Archive session
    // popup, don't play anything on exit (esc)").
    const bool known = it != modals.end();
    if (cue && !(yes && known && it->second.ownCue) && !(!yes && known && !it->second.cancelCue))
        modalCue(view, yes, known ? std::string_view(it->second.acceptCue) : std::string_view("confirm"));
    if (!yes || it == modals.end()) return;
    const std::string& action = it->second.action;
    if (action == "archive_session") {
        // A session closes: with own_cue its close cue comes from the one close point, FrameHost's archiveSession
        // (View::chirpClosed), in place of the accept cue; without (the shipped archive_session, accept_cue "select":
        // Glenn, 2026-12-05) the accept cue above is its one sound.
        if (view.archiveSession) view.archiveSession(ask.subject, known && it->second.ownCue);
    } else if (action == "clear_session") {
        view.clearAsked = ask.tab;  // /clear, as typed, on that tab's prompt in the next round (Builder::build)
    } else if (action == "logout") {
        if (view.logout && !view.logout() && view.problem.empty()) view.problem = view.look->words.logout_failed;
    }
}

bool openAccountDialog(View& view, AccountMenuView::Dialog dialog) {
    using Dialog = AccountMenuView::Dialog;
    auto& menu = view.accounts;
    if (!view.model || !view.model->tab_count() || view.model->tab(view.model->active()).kind != TabKind::AI) {
        view.problem = view.look->words.open_ai_account;
        return false;
    }
    const Tab& tab = view.model->tab(view.model->active());
    const std::string name(tab.displayName());
    menu.gesture.cancel();
    view.sessionMenu.gesture.dismiss();
    view.sessionMenu.rows.clear();
    menu.dialogRows.clear();
    if (dialog == Dialog::Account || dialog == Dialog::Select) {
        const auto rows = view.accountMenuRows ? view.accountMenuRows() : std::nullopt;
        if (!rows) {
            view.problem = view.accountMenuRows ? uiFormat(view.look->words.account_switch_pending, {{"ai", name}}) :
                view.look->words.connect_choose_account;
            return false;
        }
        // /account lists every linked account, signed in or not (the /login card folded in: Glenn, 2026-12-02, "They
        // both need to the same thing exactly"; named /account since 2026-12-04); the signed-in accounts dialog the
        // signed-in ones and the row that opens the /account card.
        menu.dialogRows = dialog == Dialog::Select && view.accountLoginRows ? view.accountLoginRows() : *rows;
    } else if (dialog == Dialog::Logout) {
        if (!view.logoutTarget || !view.logoutTarget(menu.logoutAccount, menu.logoutShown, menu.logoutNext)) {
            if (view.problem.empty()) view.problem = view.look->words.connect_sign_out;
            return false;
        }
        // /logout asks with the policy's logout modal (window.star _modals); its yes signs the AI out (answerModal).
        menu.dialog = Dialog::None;
        menu.dialogTab = tab.id;    // the tab the sign-out is for (FrameHost's logout checks it)
        if (!openModalCard(view, "logout", 0, {{"ai", name}, {"account", menu.logoutShown}})) return false;
        view.problem.clear();
        return true;
    } else {
        return false;
    }
    view.problem.clear();
    menu.dialog = dialog;
    const auto current = std::find_if(menu.dialogRows.begin(), menu.dialogRows.end(), [](const auto& row) { return row.current; });
    menu.loginHighlighted = current == menu.dialogRows.end() ? 0 : std::size_t(current - menu.dialogRows.begin());
    view.lastHighlightedAccount.clear();
    menu.dialogTab = tab.id;
    return true;
}

// The account menu's rows after the accounts and the sign-in row: the touch forms of Command-H, Command-M and Command-E
// (touch_keys.h), each while the policy binds its key. Hide mode is checked while it is on; the model's and the effort's
// rows name the session's model and effort, and lifting on one opens its picker as its key does.
static void addKeyRows(View& view, std::vector<AccountMenuRow>& rows) {
    std::string modelName, effort, catalog;
    if (view.sessionCapabilities) view.sessionCapabilities(modelName, effort, catalog);
    const auto& words = view.look->words;
    for (const auto& key : kTouchMenuKeys) {
        if (!touchShortcut(view.windowApp.shortcuts, key.action)) continue;
        AccountMenuRow row{{}, {}, false, false, std::string(key.action)};
        if (key.command == WindowCommand::HideMode) {
            row.text = words.hide_mode_item;
            row.current = view.hideMode;
        } else if (key.type == "picker:model") {
            row.text = modelName.empty() ? words.model_item_unknown : uiFormat(words.model_item, {{"model", modelName}});
        } else {
            row.text = effort.empty() ? words.effort_item_unknown : uiFormat(words.effort_item, {{"effort", effort}});
        }
        rows.push_back(std::move(row));
    }
}

// The highlight of the selected AI's tab and its label's inset, as the last round laid them out: where the session menu
// drops from. False when the round drew no AI tab.
static bool sessionMenuAnchor(View& view, PrLayoutTree* tree, MenuBox& box, float& textInset) {
    if (view.menuAnchor == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, view.menuAnchor)) return false;
    const auto r = prLayoutRectToPx(prLayoutNodeBounds(tree, view.menuAnchor, PrLayoutCoordinates_Viewport));
    box = MenuBox{r.left, r.top, r.right, r.bottom};
    textInset = -1;
    if (view.menuAnchorText != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.menuAnchorText)) {
        const auto t = prLayoutRectToPx(prLayoutNodeBounds(tree, view.menuAnchorText, PrLayoutCoordinates_Viewport));
        textInset = std::max(0.0f, t.left - box.left);
    }
    return true;
}

// Whether nothing modal is up that the session menu would open over: no dialog, secret, picker, choice or help sheet.
static bool sessionMenuFree(const View& view) {
    return view.accounts.dialog == AccountMenuView::Dialog::None &&
        (view.secrets == nullptr || view.secrets->showing() == nullptr) && !view.accountPicker &&
        view.choiceKind.empty() && !view.help.open && !view.modal && !view.archived.open();
}

// The step cue of a menu's Up/Down: only when the light moved. A step that leaves it where it was (stopped at an end)
// plays nothing (Glenn, 2026-12-04: "if i go up/down in the menu, but no selection is change, do not play the tink
// sound. this applies to all up/down menus. and all left/right tab selection :)"). The account menu's and the
// pickers' steps, and the tab cue (Builder: only when the selected tab changed), already play on a change alone.
static void stepCue(View& view, std::optional<std::size_t> before, std::optional<std::size_t> after) {
    if (before != after && view.playChirp) view.playChirp(view.windowApp.surface.stepChirp);
}

bool commandSessionMenu(View& view, PrLayoutTree* tree, int step) {
    auto& menu = view.sessionMenu;
    auto& gesture = menu.gesture;
    if (step != -1 && step != 1) return false;
    gesture.setWrap(view.windowApp.surface.flags.session_menu_wrap_sessions);
    if (gesture.phase() == SessionMenuGesture::Phase::Open) {
        // Open (by the keys or a click): the light moves one row, stopping at the ends unless ui_flags
        // session_menu_wrap_sessions; nothing is shown until Enter.
        const auto before = gesture.hovered();
        if (!gesture.command(step > 0, menu.rows.size(), std::nullopt).consumed) return false;
        stepCue(view, before, gesture.hovered());
        return true;
    }
    if (gesture.phase() != SessionMenuGesture::Phase::Closed || !sessionMenuFree(view) || !view.model ||
            !view.model->tab_count() || view.model->tab(view.model->active()).kind != TabKind::AI || !view.sessionList)
        return false;
    MenuBox box;
    float inset = -1;
    if (!sessionMenuAnchor(view, tree, box, inset)) return false;
    auto rows = view.sessionList();
    if (rows.empty()) return false;
    const auto shown = std::find_if(rows.begin(), rows.end(), [](const SessionMenuRow& r) { return r.shown; });
    const std::optional<std::size_t> at = shown == rows.end() ? std::nullopt :
        std::optional<std::size_t>(std::size_t(shown - rows.begin()));
    if (!gesture.command(step > 0, rows.size(), at).opened) return false;
    menu.anchor = box;
    menu.textInset = inset;
    menu.tab = menu.homeTab = view.model->tab(view.model->active()).id;
    menu.rows = std::move(rows);
    menu.layout = {};
    // The session menu opens with the step tink (sounds.session_menu_open; Glenn, 2026-12-04: "play the up/down
    // tink when you first open the session menu"); never the overlay's open cue.
    if (view.playChirp && view.windowApp.surface.sessionMenuOpenChirp.gain > 0) view.playChirp(view.windowApp.surface.sessionMenuOpenChirp);
    return true;
}

// A Command tab key selected a tab with the menu open, or following (routeSessionMenu): the menu follows the selection
// in this round (SessionMenuGesture::tabStep). On an AI's tab with sessions it opens under that tab, keyed, the shown
// session lit, with no cue of its own (the tab key's is the one); on any other tab none shows. Nothing of the menu left
// behind is applied. `moved`: the selection changed (false at an end, or the tab already selected: nothing changes).
void followSessionMenu(View& view, PrLayoutTree* tree, bool moved) {
    auto& menu = view.sessionMenu;
    if (!view.model) return;
    auto& model = *view.model;
    const std::size_t at = model.active();
    const bool ai = at < model.tab_count() && model.tab(at).kind == TabKind::AI && !model.tab(at).primaryChat() &&
        view.sessionList;
    std::vector<SessionMenuRow> rows;
    PrLayoutNode node = kPrLayoutNodeNone;
    if (ai && at < view.tabNodes.size()) node = view.tabNodes[at];
    const bool placed = node != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, node);
    if (moved && ai && placed) rows = view.sessionList();
    const auto shown = std::find_if(rows.begin(), rows.end(), [](const SessionMenuRow& row) { return row.shown; });
    const std::optional<std::size_t> lit = shown == rows.end() ? std::nullopt :
        std::optional<std::size_t>(std::size_t(shown - rows.begin()));
    menu.gesture.setWrap(view.windowApp.surface.flags.session_menu_wrap_sessions);
    (void)menu.gesture.tabStep(view.windowApp.surface.flags.session_menu_follows_tab_step, moved,
                               ai && placed && !rows.empty(), rows.size(), lit);
    if (!moved) return;
    if (menu.gesture.open()) {
        const auto r = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
        menu.anchor = MenuBox{r.left, r.top, r.right, r.bottom};
        menu.tab = menu.homeTab = model.tab(at).id;
        menu.rows = std::move(rows);
        menu.layout = {};
    } else {
        menu.tab = ~std::size_t(0);
        menu.rows.clear();
    }
}

bool routeSessionMenu(View& view, PrUi* ui, const PrAppEvent& event) {
    auto& menu = view.sessionMenu;
    auto& gesture = menu.gesture;
    // The pointer's menu: on a touch screen the double-tap account menu stays under the tab (routeAccountMenu). There
    // the session menu opens by Command-Up/Down alone; its keys are below, and a press anywhere closes it.
    if (view.touchScreen && event.kind != PrAppEventKind_KeyDown && event.kind != PrAppEventKind_KeyUp &&
            !(gesture.open() && (event.kind == PrAppEventKind_Text || event.kind == PrAppEventKind_Paste ||
                                 event.kind == PrAppEventKind_CompositionUpdate ||
                                 event.kind == PrAppEventKind_CompositionEnd))) {
        if (event.kind == PrAppEventKind_PointerDown && gesture.open()) {
            gesture.dismiss();
            menu.tab = ~std::size_t(0);
            menu.rows.clear();
            if (ui) prUiRequestFrame(ui);
            return true;
        }
        return false;
    }
    gesture.setWrap(view.windowApp.surface.flags.session_menu_wrap_sessions);
    gesture.setThreshold(view.windowApp.surface.accountMenu.tabMoveThreshold);
    const PrVec2 p = event.pointer.position;
    SessionMenuGesture::Step step;
    const auto pick = [&](const std::vector<SessionMenuRow>& rows, std::optional<std::size_t> chosen) {
        if (!chosen || *chosen >= rows.size() || !view.model || !view.model->tab_count() ||
                view.model->tab(view.model->active()).id != menu.tab)
            return;
        // A pick plays the select cue, once, even on the session already shown and in a menu of one row (Glenn,
        // 2026-12-04: "If there is only one session, and even if it is the saem one as current in an AI, play the
        // select sound."; "when you press enter. just for feedbakc").
        const auto& row = rows[*chosen];
        if (view.playChirp) view.playChirp(view.windowApp.surface.confirmChirp);
        if (!row.shown && view.showSession) {
            view.prompted = ~std::size_t(0);
            view.showSession(row.id);
        }
    };
    switch (event.kind) {
        case PrAppEventKind_Text:
        case PrAppEventKind_Paste:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd:
            // Modal for keys: nothing typed, pasted or composed reaches the prompt while the menu shows.
            return gesture.open();
        case PrAppEventKind_KeyDown:
        case PrAppEventKind_KeyUp: {
            const auto key = event.keyboard.key;
            // Command pressed or let go: a tab key carries the menu no more (SessionMenuGesture::tabStep). The key that is
            // Command here (style.h, by key position): Meta on a Mac, Alt on a PC keyboard, where Meta is Option.
            if (style::isCommandKey(key)) gesture.unfollow();
            const auto modifiers = PrAppModifierFlags(event.modifiers & ~PrAppModifierFlag_CapsLock);
            // A Command tab key (window.star select_tab: Command-Left/Right, Command-1/2/3...) with the menu open, or
            // while it follows since such a key found it open: the key selects its tab as it always does, and the menu
            // follows the selection in the same round (view.cpp SelectTab, followSessionMenu; ui_flags
            // session_menu_follows_tab_step). Glenn, 2026-12-04: "holding cmd, if you go left/right, and you already have
            // an ai session menu open, for each AI tab you select, open its session menu too when selected. close when
            // not selected. stick with standard cmd-left/right behavior (all tab groups)"; "when i go cmd-1/2/3, if i
            // have had a session menu up, and have not let go of cmd, and the tab selected is an AI, open its session
            // menu. thx". Its repeats run as the binding's repeating_keys say.
            if (event.kind == PrAppEventKind_KeyDown && view.windowApp.surface.flags.session_menu_follows_tab_step &&
                    (gesture.phase() == SessionMenuGesture::Phase::Open || gesture.following()) &&
                    std::any_of(view.windowApp.shortcuts.begin(), view.windowApp.shortcuts.end(), [&](const Shortcut& s) {
                        return s.command == WindowCommand::SelectTab && s.key == key && s.modifiers == modifiers;
                    })) {
                menu.followStep = true;
                return false;
            }
            if (gesture.phase() != SessionMenuGesture::Phase::Open) return false;
            // A modifier alone is no key: it passes, so the chords after it read right.
            if (key == PrAppKey_Shift || key == PrAppKey_Control || key == PrAppKey_Alt || key == PrAppKey_Meta ||
                    key == PrAppKey_CapsLock || key == PrAppKey_Fn)
                return false;
            // The menu's keys are config's (ui_keys previous, next, confirm, dismiss), and the window's previous or next
            // session chord (window.star _WINDOW_KEYS previous_session, next_session: Command-Up/Down) moves the light as
            // Up and Down do. Plain Left and Right are no keys of the menu (Glenn, 2026-12-04: "skip the left/right
            // without cmd"): taken, as any other key, and nothing plays.
            const auto is = [&](const std::string& name) {
                PrAppKey k{};
                PrAppModifierFlags m{};
                return !name.empty() && uiChord(name, k, m) && k == key && m == modifiers;
            };
            const auto& keys = view.windowApp.surface.keys;
            // A window binding listed in session_menu_passes (window.star _SESSION_MENU_PASSES: Command-N, Command-W,
            // help, and the tab keys Command-Left/Right and Command-1/2/3) still runs: the menu closes on its press,
            // nothing of it applied, and the key goes on to the binding, from the tab the menu was under. Command-W asks
            // about the session lit in the menu, not the one shown (Glenn, 2026-12-04: "even while I have the menu open
            // for the AI session menu, cmd-N should work"; "When the menu is open for an AI tab session, cmd-left/right
            // goes left right (ignoring the menu), and cmd-1/2/3 just selects (again ignoring the menu).")
            const auto passing = std::find_if(view.windowApp.shortcuts.begin(), view.windowApp.shortcuts.end(),
                [&](const Shortcut& s) { return s.passesSessionMenu && s.key == key && s.modifiers == modifiers; });
            if (passing != view.windowApp.shortcuts.end()) {
                if (event.kind == PrAppEventKind_KeyUp || event.keyboard.repeat) return true;
                const auto lit = gesture.hovered();
                const auto rows = menu.rows;
                if (gesture.pass(true).consumed) return true;
                menu.archiveRow = passing->command == WindowCommand::ArchiveSession && lit && *lit < rows.size()
                    ? rows[*lit].id : 0;
                menu.tab = ~std::size_t(0);
                menu.rows.clear();
                if (ui) prUiRequestFrame(ui);
                return false;
            }
            const auto bound = std::find_if(view.windowApp.shortcuts.begin(), view.windowApp.shortcuts.end(),
                [&](const Shortcut& s) {
                    return s.command == WindowCommand::StepSession && s.key == key && s.modifiers == modifiers;
                });
            // Enter and Escape answer the menu with Command still held too, as the menu's own keys (Glenn, 2026-12-05:
            // "Can you please fix it so that even if i am still holding cmd, enter will select the session from the
            // menu. same for esc"): the menu opened by Command-Up/Down is above the prompt, so while it shows
            // Command-Enter is never the prompt's send nor Command-Escape a stop. Command is style.h's, by key position
            // (Meta on a Mac, Alt on a PC keyboard).
            const auto orCommand = [&](const std::string& name) {
                PrAppKey ck{};
                PrAppModifierFlags cm{};
                return is(name) || (!name.empty() && uiChord(name, ck, cm) && ck == key &&
                                    PrAppModifierFlags(cm | style::kCommand) == modifiers);
            };
            std::optional<SessionMenuGesture::Key> k;
            if (bound != view.windowApp.shortcuts.end()) k = bound->argument > 0 ? SessionMenuGesture::Key::Down
                                                                                  : SessionMenuGesture::Key::Up;
            else if (is(keys.previous)) k = SessionMenuGesture::Key::Up;
            else if (is(keys.next)) k = SessionMenuGesture::Key::Down;
            else if (orCommand(keys.confirm)) k = SessionMenuGesture::Key::Enter;
            else if (orCommand(keys.dismiss)) k = SessionMenuGesture::Key::Escape;
            // Any other key is the menu's and does nothing: it is modal for keys until Enter or Escape (Glenn,
            // 2026-12-04, "i then press enter to select", "or esc to abort"; agreed "sure" to the modal menu).
            else k = SessionMenuGesture::Key::Other;
            // The menu's keys are its own, the lift too; they act on the press only, as every binding, except that a
            // held Up or Down keeps stepping on the key's repeat (ui_flags session_menu_repeats; Glenn, 2026-12-04:
            // "repeats don't work in session menu up/down").
            const bool steps = k && (*k == SessionMenuGesture::Key::Up || *k == SessionMenuGesture::Key::Down);
            if (event.kind == PrAppEventKind_KeyUp) return true;
            if (event.keyboard.repeat && !(steps && view.windowApp.surface.flags.session_menu_repeats)) return true;
            const auto rows = menu.rows;
            const auto home = menu.homeTab;
            const auto before = gesture.hovered();
            step = gesture.key(*k, rows.size());
            pick(rows, step.chosen);
            if (*k == SessionMenuGesture::Key::Up || *k == SessionMenuGesture::Key::Down) {
                stepCue(view, before, gesture.hovered());
            } else if (*k == SessionMenuGesture::Key::Escape) {
                // Escape out of the session menu is silent unless sounds.menu_close is configured (Glenn, 2026-12-04:
                // "Please no sound when I esc out of the session menu").
                if (view.windowApp.surface.menuCloseChirp.gain > 0) view.chirp(view.windowApp.surface.menuCloseChirp);
                // Escape goes back to the tab the menu first opened on, its session as it was (a menu that followed a
                // tab key opened on that tab: followSessionMenu).
                if (step.closed && view.model && home != menu.tab)
                    for (std::size_t i = 0; i < view.model->tab_count(); ++i)
                        if (view.model->tab(i).id == home) view.model->select_tab(i);
            }
            break;
        }
        case PrAppEventKind_PointerDown: {
            // Only one click on the selected AI's tab opens the menu (Glenn, 2026-12-04: "it should be the click when the
            // tab is already selected"): a press on a tab not selected only selects it, and the second press of a
            // double-click is not one click, so a double-click on a tab selects it and opens nothing.
            bool onAnchor = false;
            std::vector<SessionMenuRow> rows;
            if (ui && sessionMenuFree(view) && !gesture.open() && event.pointer.button == 0 && event.pointer.clicks == 1 &&
                    view.model && view.model->tab_count() && view.model->tab(view.model->active()).kind == TabKind::AI &&
                    view.sessionList) {
                MenuBox box;
                float inset = -1;
                // A menu to pick from: two live sessions or more (one has nothing else to show).
                if (sessionMenuAnchor(view, prUiTree(ui), box, inset) && box.contains(p.x, p.y) &&
                        (rows = view.sessionList()).size() >= 2) {
                    onAnchor = true;
                    menu.anchor = box;
                    menu.textInset = inset;
                }
            }
            if (!gesture.open() && event.pointer.button != 0) return false;
            step = gesture.down(p.x, p.y, onAnchor, menu.layout);
            if (step.opened) {
                menu.tab = menu.homeTab = view.model->tab(view.model->active()).id;
                menu.rows = std::move(rows);
                menu.layout = {};
                // The session menu opens with the step tink (sounds.session_menu_open; Glenn, 2026-12-04: "play the up/down
                // tink when you first open the session menu"); never the overlay's open cue.
                if (view.playChirp && view.windowApp.surface.sessionMenuOpenChirp.gain > 0) view.playChirp(view.windowApp.surface.sessionMenuOpenChirp);
            }
            break;
        }
        case PrAppEventKind_PointerMove: {
            const auto before = gesture.hovered();
            step = gesture.move(p.x, p.y, menu.layout);
            if (step.startTabMove && ui) {
                // The press was the menu's; it becomes the tab's drag: the strip gets the press where it began, then
                // this movement, past the kit's own threshold, as if it had seen them all along.
                PrAppEvent press = event;
                press.kind = PrAppEventKind_PointerDown;
                press.pointer.position = PrVec2{gesture.originX(), gesture.originY()};
                press.pointer.clicks = 1;
                prUiPushEvent(ui, kPrUiViewportMain, &press);
                prUiPushEvent(ui, kPrUiViewportMain, &event);
                prUiRequestFrame(ui);
                menu.tab = ~std::size_t(0);
                menu.rows.clear();
                return true;
            }
            if (gesture.hovered() != before) {
                if (gesture.hovered() && view.playChirp) view.playChirp(view.windowApp.surface.stepChirp);
                if (ui) prUiRequestFrame(ui);
            }
            break;
        }
        case PrAppEventKind_PointerUp: {
            const auto rows = menu.rows;
            step = gesture.up(p.x, p.y, menu.layout);
            pick(rows, step.chosen);
            break;
        }
        case PrAppEventKind_PointerCancel:
            step = gesture.cancel();
            break;
        default:
            return false;
    }
    if (step.closed) {
        menu.tab = ~std::size_t(0);
        menu.rows.clear();
    }
    if ((step.consumed || step.closed) && ui) prUiRequestFrame(ui);
    return step.consumed;
}

bool copyImage(View& view, const ClipImage& image, PrLayoutNode box) {
    const auto& surface = view.windowApp.surface;
    // The original bytes, as the server read them from the file, never the texture drawn (image_clip.h clipOfImage).
    const bool copied = view.copyClip ? view.copyClip(clipOfImage(image, surface.words.image_clip_text))
                                      : view.copy && view.copy(imageClipText(image, surface.words.image_clip_text));
    if (!copied) {
        view.problem = uiFormat(surface.words.image_copy_failed, {{"image", image.path}});
        return false;
    }
    // Once per copy, on the press: the generic selection sound, the tab's bloop (sounds.select; Glenn, 2026-12-10:
    // "you should make a sound and flash the image white very briefly", then "i like bloop"), never Command-C's
    // sounds.copy; and the image's flash.
    view.chirp(surface.selectChirp);
    view.flashBox = box;
    view.flashStart = view.time;
    return true;
}

void quoteImageIntoPrompt(View& view, PrUi* ui, const ClipImage& image,
                          const std::function<bool(std::string, std::string)>& stage) {
    if (!view.model || !view.model->tab_count() || !image.bytes || !stage) return;
    Model& model = *view.model;
    const auto active = model.active();
    if (model.tab(active).kind != TabKind::AI) return;
    // The image itself, its original bytes, staged as a pasted image is (FrameHost::stageFile): sent with the next
    // message. The draft's text and the clipboard stay as they are.
    if (!stage(imageFileName(image), *image.bytes)) return;
    view.promptDismissed = false;
    view.promptCaret = static_cast<uint32_t>(model.tab(active).draft.size());
    view.prompted = ~std::size_t(0);
    PrLayoutTree* tree = ui ? prUiTree(ui) : nullptr;
    if (tree && view.prompt != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.prompt)) prUiSetFocus(ui, view.prompt);
}

bool routeImageMenu(View& view, PrUi* ui, const PrAppEvent& event) {
    auto& menu = view.imageMenu;
    auto& gesture = menu.gesture;
    const auto& surface = view.windowApp.surface;
    const PrVec2 p = event.pointer.position;
    ImageMenuGesture::Step step;
    const auto pick = [&](std::optional<std::size_t> chosen) {
        if (chosen && *chosen == 0) copyImage(view, menu.image, menu.box);
    };
    switch (event.kind) {
        case PrAppEventKind_PointerDown: {
            // A right press (a two-finger click) on a reply's image in the AI tab shown; never a finger's.
            const bool secondary = event.pointer.button == 1 && event.pointer.type != PrAppPointerType_Touch;
            std::optional<ClipImage> image;
            PrLayoutNode box = kPrLayoutNodeNone;
            if (secondary && surface.flags.image_copy && view.model && view.model->tab_count() &&
                    view.model->tab(view.model->active()).kind == TabKind::AI)
                image = view.selection.imageAt(p, view.transcript, &box);
            if (image && !image->bytes) image.reset();
            if (!gesture.open() && !image) return false;
            step = gesture.down(p.x, p.y, secondary, image.has_value(), menu.layout);
            if (step.opened) {
                menu.image = std::move(*image);
                menu.box = box;
                menu.tab = view.model->tab(view.model->active()).id;
                menu.x = p.x;
                menu.y = p.y;
                // Laid out at once (the round lays it out again with its text measured), so the lift has a menu.
                menu.layout = layoutImageMenu(p.x, p.y, 1, menu.layout.textMax, view.extent.x, view.extent.y,
                                              surface.accountMenu);
            }
            pick(step.chosen);
            break;
        }
        case PrAppEventKind_PointerMove: {
            const auto before = gesture.lit();
            step = gesture.move(p.x, p.y, menu.layout);
            if (gesture.lit() != before) {
                if (gesture.lit() && view.playChirp) view.playChirp(surface.stepChirp);
                if (ui) prUiRequestFrame(ui);
            }
            break;
        }
        case PrAppEventKind_PointerUp:
            step = gesture.up(p.x, p.y, menu.layout);
            pick(step.chosen);
            break;
        case PrAppEventKind_PointerCancel:
            step = gesture.cancel();
            break;
        case PrAppEventKind_Scroll:
            // A scroll closes it, nothing done, and scrolls as ever.
            step = gesture.cancel();
            step.consumed = false;
            break;
        case PrAppEventKind_Text:
        case PrAppEventKind_Paste:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd:
            return gesture.phase() == ImageMenuGesture::Phase::Open;
        case PrAppEventKind_KeyDown:
        case PrAppEventKind_KeyUp: {
            if (gesture.phase() != ImageMenuGesture::Phase::Open) return false;
            const auto key = event.keyboard.key;
            if (key == PrAppKey_Shift || key == PrAppKey_Control || key == PrAppKey_Alt || key == PrAppKey_Meta ||
                    key == PrAppKey_CapsLock || key == PrAppKey_Fn)
                return false;
            // On the press only, as every binding: the lift and a held key's repeats are taken and do nothing.
            if (event.kind == PrAppEventKind_KeyUp || event.keyboard.repeat) return true;
            const auto modifiers = PrAppModifierFlags(event.modifiers & ~PrAppModifierFlag_CapsLock);
            const auto is = [&](const std::string& name) {
                PrAppKey k{};
                PrAppModifierFlags m{};
                return !name.empty() && uiChord(name, k, m) && k == key && m == modifiers;
            };
            const auto& keys = surface.keys;
            auto k = ImageMenuGesture::Key::Other;
            if (is(keys.previous)) k = ImageMenuGesture::Key::Up;
            else if (is(keys.next)) k = ImageMenuGesture::Key::Down;
            else if (is(keys.confirm)) k = ImageMenuGesture::Key::Enter;
            else if (is(keys.dismiss)) k = ImageMenuGesture::Key::Escape;
            const auto before = gesture.lit();
            step = gesture.key(k, 1);
            if (gesture.lit() != before && gesture.lit()) stepCue(view, before, gesture.lit());
            pick(step.chosen);
            break;
        }
        default:
            return false;
    }
    if ((step.consumed || step.closed) && ui) prUiRequestFrame(ui);
    return step.consumed;
}

void routeImageLongPress(View& view, PrUi* ui, const PrAppEvent& event) {
    (void)ui;
    const PrVec2 p = event.pointer.position;
    switch (event.kind) {
        case PrAppEventKind_PointerDown: {
            // A finger alone (the mouse's press is the right press's menu), on a reply's image in the AI tab shown.
            std::optional<ClipImage> image;
            PrLayoutNode box = kPrLayoutNodeNone;
            if (event.pointer.type == PrAppPointerType_Touch && event.pointer.button == 0 &&
                    view.windowApp.surface.flags.image_copy && view.model && view.model->tab_count() &&
                    view.model->tab(view.model->active()).kind == TabKind::AI)
                image = view.selection.imageAt(p, view.transcript, &box);
            if (image && !image->bytes) image.reset();
            view.longPress.press(p.x, p.y, view.time, image.has_value());
            if (image) {
                view.longPressImage = std::move(*image);
                view.longPressBox = box;
            }
            break;
        }
        case PrAppEventKind_PointerMove:
            view.longPress.move(p.x, p.y, float(kSlopPixels));
            break;
        case PrAppEventKind_PointerUp:
        case PrAppEventKind_PointerCancel:
        case PrAppEventKind_Scroll:
            view.longPress.end();
            break;
        default:
            break;
    }
}

void tickImageLongPress(View& view, PrUi* ui, double now) {
    if (!view.longPress.armed()) return;
    if (!view.windowApp.surface.flags.image_copy) {
        view.longPress.end();
        return;
    }
    if (view.longPress.tick(now, view.windowApp.surface.ui.image_long_press_ms / 1000.0)) {
        copyImage(view, view.longPressImage, view.longPressBox);
        if (ui) prUiRequestFrame(ui);
    }
}

bool routeAccountMenu(View& view, PrUi* ui, const PrAppEvent& event) {
    // A touch screen's menu: on a desktop a double-click on the AI's tab opens none (Glenn, 2026-12-04: "remove the
    // account selection double click on tab for AIs"); the pointer's menu there is the session menu.
    if (!view.touchScreen) return false;
    auto& menu = view.accounts;
    auto& gesture = menu.gesture;
    gesture.setThreshold(view.windowApp.surface.accountMenu.tabMoveThreshold);
    const PrVec2 p = event.pointer.position;
    AccountMenuGesture::Step step;
    switch (event.kind) {
        case PrAppEventKind_PointerDown: {
            bool onAnchor = false;
            std::optional<std::vector<AccountMenuRow>> rows;
            const bool free = menu.dialog == AccountMenuView::Dialog::None &&
                (view.secrets == nullptr || view.secrets->showing() == nullptr) && !view.accountPicker &&
                view.choiceKind.empty();
            if (ui && free && event.pointer.button == 0 && event.pointer.clicks == 2 && view.model && view.model->tab_count() &&
                    view.model->tab(view.model->active()).kind == TabKind::AI && view.accountMenuRows) {
                auto* tree = prUiTree(ui);
                if (view.menuAnchor != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.menuAnchor)) {
                    const auto r = prLayoutRectToPx(prLayoutNodeBounds(tree, view.menuAnchor, PrLayoutCoordinates_Viewport));
                    const MenuBox box{r.left, r.top, r.right, r.bottom};
                    if (box.contains(p.x, p.y) && (rows = view.accountMenuRows()) && !rows->empty()) {
                        addKeyRows(view, *rows);
                        onAnchor = true;
                        menu.anchor = box;
                        menu.textInset = -1;
                        if (view.menuAnchorText != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.menuAnchorText)) {
                            const auto t = prLayoutRectToPx(prLayoutNodeBounds(tree, view.menuAnchorText,
                                                                               PrLayoutCoordinates_Viewport));
                            menu.textInset = std::max(0.0f, t.left - box.left);
                        }
                    }
                }
            }
            step = gesture.down(p.x, p.y, onAnchor);
            if (step.opened) {
                menu.tab = view.model->tab(view.model->active()).id;
                menu.rows = std::move(*rows);
                menu.layout = {};
                if (view.playChirp && view.windowApp.surface.menuOpenChirp.gain > 0) view.playChirp(view.windowApp.surface.menuOpenChirp);  // sounds.menu_open: never the overlay's open cue; silent unless configured
            }
            break;
        }
        case PrAppEventKind_PointerMove: {
            const auto before = gesture.hovered();
            step = gesture.move(p.x, p.y, menu.layout);
            if (step.startTabMove && ui) {
                // The press was the menu's; it becomes the tab's drag: the strip gets the press where it began, then
                // this movement, past the kit's own threshold, as if it had seen them all along.
                PrAppEvent press = event;
                press.kind = PrAppEventKind_PointerDown;
                press.pointer.position = PrVec2{gesture.originX(), gesture.originY()};
                prUiPushEvent(ui, kPrUiViewportMain, &press);
                prUiPushEvent(ui, kPrUiViewportMain, &event);
                prUiRequestFrame(ui);
                return true;
            }
            if (gesture.hovered() != before && gesture.hovered() && view.playChirp)
                view.playChirp(view.windowApp.surface.stepChirp);
            break;
        }
        case PrAppEventKind_PointerUp: {
            const auto rows = menu.rows;
            step = gesture.up(p.x, p.y, menu.layout);
            if (step.chosen && *step.chosen < rows.size() && view.model && view.model->tab_count() &&
                    view.model->tab(view.model->active()).id == menu.tab) {
                const auto& row = rows[*step.chosen];
                if (!row.action.empty()) {
                    // A key's row: its key's binding, run by the next round as the key's press is (View::touchShortcuts).
                    if (const auto key = touchShortcut(view.windowApp.shortcuts, row.action))
                        view.touchShortcuts.push_back(*key);
                } else if (row.signIn) {
                    openAccountDialog(view, AccountMenuView::Dialog::Select);
                } else if (!row.current && view.switchAccount) {
                    if (view.playChirp) view.playChirp(view.windowApp.surface.confirmChirp);
                    view.switchAccount(row.account);
                }
            }
            break;
        }
        case PrAppEventKind_PointerCancel:
            step = gesture.cancel();
            break;
        default:
            return false;
    }
    if (step.closed) {
        menu.tab = ~std::size_t(0);
        menu.rows.clear();
    }
    if ((step.consumed || step.closed) && ui) prUiRequestFrame(ui);
    return step.consumed;
}

extern const unsigned char kHelpBanner[];
extern const std::size_t kHelpBannerSize;

const PrTextureSource* helpBannerSource(View& view, PrTextureCache* textures) {
    if (!view.help.banner) {
        static const auto bytes = std::make_shared<const std::string>(reinterpret_cast<const char*>(kHelpBanner),
            kHelpBannerSize);
        view.help.banner = view.pictureLoads.want(bytes, textures);
    }
    return view.help.banner && view.help.banner->done ? view.help.banner->source : nullptr;
}

bool openHelp(View& view) {
    if (view.help.open) return true;
    std::string why;
    HelpSheet sheet;
    if (!view.application || !helpSheetOf(*view.application, sheet, why)) {
        const auto& words = view.windowApp.surface.words;
        view.problem = uiFormat(words.help_failed, {{"reason", why.empty() ? words.help_missing : why}});
        return false;
    }
    view.help.sheet = std::move(sheet);
    ++view.help.sheetGeneration;
    view.help.open = true;
    view.help.scrollTo.reset();     // the sheet's nodes are new: it opens at its top
    view.selection.clear();
    return true;
}

void closeHelp(View& view) {
    view.help.open = false;
    view.help.scrollTo.reset();
}

std::string askLine(const SecretAsk& ask) {
    std::string line = !ask.why.empty() ? ask.why : ask.account.empty() ? ask.what : ask.account + ": " + ask.what;
    return ask.asker.empty() ? line : ask.asker + ": " + line;
}

std::string_view askValue(std::string_view text) {
    const auto cut = [](std::string_view t) {
        while (!t.empty() && (t.front() == ' ' || t.front() == '\t' || t.front() == '\r' || t.front() == '\n')) t.remove_prefix(1);
        while (!t.empty() && (t.back() == ' ' || t.back() == '\t' || t.back() == '\r' || t.back() == '\n')) t.remove_suffix(1);
        return t;
    };
    text = cut(text);
    // A pair of quote marks around it: straight, curly or a backtick, as a copy from a page or a chat brings them.
    static constexpr std::pair<std::string_view, std::string_view> kQuotes[] = {
        {"\"", "\""}, {"'", "'"}, {"`", "`"}, {"\xe2\x80\x9c", "\xe2\x80\x9d"}, {"\xe2\x80\x98", "\xe2\x80\x99"}};
    for (bool again = true; again;) {
        again = false;
        for (const auto& [open, close] : kQuotes) {
            if (text.size() >= open.size() + close.size() && text.starts_with(open) && text.ends_with(close)) {
                text = cut(text.substr(open.size(), text.size() - open.size() - close.size()));
                again = true;
            }
        }
    }
    return text;
}

const char* openModal(const View& view) {
    using Dialog = AccountMenuView::Dialog;
    if (view.help.open) return "help";
    if (view.modal) return "modal";
    if (view.archived.open()) return "archived";
    if (view.secrets && view.secrets->showing()) return "secret";
    if (view.serverChoice && view.serverChoice->asking()) return "server";
    if (view.accounts.dialog != Dialog::None) return view.accounts.slotPicker() ? "account_modal" : "account_dialog";
    if (view.limitShown && view.limitDismissed != view.windowApp.limitOffer) return "limit";
    if (view.selectorVisible() || view.accountPicker) return "account_selector";   // the model and effort pickers too
    return nullptr;
}

bool dismissModal(View& view, PrUi* ui) {
    const char* kind = openModal(view);
    if (kind == nullptr) return false;
    // The sound first, on the key itself: input feedback never waits on the work it starts.
    modalCue(view, false);
    const std::string_view k = kind;
    if (k == "help") {
        closeHelp(view);
    } else if (k == "modal") {
        answerModal(view, false, false);            // no: nothing is done (its cue played above)
    } else if (k == "archived") {
        view.archived.close();                      // closed, nothing loaded
        view.choiceKind.clear();
        view.choiceValue.clear();
    } else if (k == "secret") {
        view.secrets->cancel();                     // the request is cancelled, as Prax's close did
    } else if (k == "server") {
        view.serverChoice->cancel();                // the server there was stays
    } else if (k == "limit") {
        view.limitDismissed = view.windowApp.limitOffer;    // closed, nothing chosen: the caption stays, alone
    } else if (k == "account_dialog" || k == "account_modal") {
        view.accounts.dialog = AccountMenuView::Dialog::None;   // closing one changes nothing
    } else if (!view.choiceKind.empty() && view.selectorVisible()) {
        view.choiceKind.clear();                    // the model or effort picker, picker:close: nothing chosen, the draft as it was
        view.choiceValue.clear();
    } else if (view.accountAction) {
        view.accountAction("dismiss");              // the selector's cancel (client/accounts.star): the picker goes
    } else {
        view.accountPicker.reset();
    }
    if (ui != nullptr) prUiRequestFrame(ui);
    return true;
}

namespace {

// The help sheet's scroll, moved by `dy` px (or to an end), within its range.
void scrollHelp(View& view, PrUi* ui, float dy, int end = 0) {
    if (ui == nullptr || view.help.scroller == kPrLayoutNodeNone) return;
    PrLayoutTree* tree = prUiTree(ui);
    if (!prLayoutNodeIsValid(tree, view.help.scroller)) return;
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(tree, view.help.scroller, &info)) return;
    auto target = info.offset;
    const float top = prLayoutUnitToPx(info.range.top), bottom = prLayoutUnitToPx(info.range.bottom);
    const float now = prLayoutUnitToPx(info.offset.y);
    const float to = end < 0 ? top : end > 0 ? bottom : std::clamp(now + dy, top, bottom);
    target.y = prLayoutUnitFromPx(to);
    prLayoutNodeSetScroll(tree, view.help.scroller, target);
    prUiRequestFrame(ui);
}

} // namespace

bool helpInput(View& view, PrUi* ui, const PrAppEvent& e) {
    const auto& plan = view.help.plan;
    const float line = plan.type.line(std::max(plan.type.text, plan.type.key), view.help.sheet.layout) +
                       view.help.sheet.layout.rowGap * plan.type.em;
    float page = view.extent.y * view.windowApp.surface.ui.scroll_page_fraction;
    if (ui != nullptr && view.help.scroller != kPrLayoutNodeNone && prLayoutNodeIsValid(prUiTree(ui), view.help.scroller)) {
        PrLayoutScrollInfo info{};
        if (prLayoutNodeScrollInfo(prUiTree(ui), view.help.scroller, &info))
            page = std::max(line, prLayoutUnitToPx(info.portExtent.y) - line);   // a page less a line, as Safari
    }
    switch (e.kind) {
    case PrAppEventKind_KeyDown: {
        const auto modifiers = PrAppModifierFlags(e.modifiers & ~PrAppModifierFlag_CapsLock);
        const auto key = e.keyboard.key;
        PrAppKey dismissKey{};
        PrAppModifierFlags dismissModifiers{};
        const bool dismiss = uiChord(view.windowApp.surface.keys.dismiss.empty() ? std::string_view("Escape")
                                         : std::string_view(view.windowApp.surface.keys.dismiss), dismissKey, dismissModifiers) &&
                             key == dismissKey && modifiers == dismissModifiers;
        // Only Escape closes it (Glenn, 2026-12-02: "fully model. nothing until you esc."): the help key, any other key
        // and any click do nothing but scroll it. On a touch screen with no keyboard the esc key in the corner is
        // Escape (below).
        if (dismiss) {
            dismissModal(view, ui);
            return true;
        }
        const bool plain = modifiers == 0, command = modifiers == style::kCommand;
        if ((plain && key == PrAppKey_Up)) scrollHelp(view, ui, -line);
        else if (plain && key == PrAppKey_Down) scrollHelp(view, ui, line);
        else if (plain && key == PrAppKey_PageUp) scrollHelp(view, ui, -page);
        else if ((plain && key == PrAppKey_PageDown) || (plain && key == PrAppKey(' '))) scrollHelp(view, ui, page);
        else if (modifiers == PrAppModifierFlag_Shift && key == PrAppKey(' ')) scrollHelp(view, ui, -page);
        else if ((plain && key == PrAppKey_Home) || (command && key == PrAppKey_Up)) scrollHelp(view, ui, 0, -1);
        else if ((plain && key == PrAppKey_End) || (command && key == PrAppKey_Down)) scrollHelp(view, ui, 0, 1);
        return true;
    }
    case PrAppEventKind_Scroll: {
        const PrVec2 pixels = prAppEventScrollPixels(&e, line);
        scrollHelp(view, ui, pixels.y);
        return true;
    }
    // A touch screen with no keyboard attached has no Escape: there the esc key in the card's corner is one, a finger's
    // tap on it sending Escape. A tap anywhere else, a mouse's click (on it too), a press the system took for a pan
    // (PointerCancel) and any press while a keyboard is attached do nothing, as the sheet is fully modal.
    case PrAppEventKind_PointerDown:
    case PrAppEventKind_PointerUp:
    case PrAppEventKind_PointerCancel: {
        const bool finger = e.pointer.type == PrAppPointerType_Touch && !view.device.hardwareKeyboard;
        bool onKey = false;
        if (finger && ui != nullptr && view.help.closeKey != kPrLayoutNodeNone &&
            prLayoutNodeIsValid(prUiTree(ui), view.help.closeKey)) {
            const PrRect key =
                prLayoutRectToPx(prLayoutNodeBounds(prUiTree(ui), view.help.closeKey, PrLayoutCoordinates_Viewport));
            const PrVec2 at = e.pointer.position;
            onKey = at.x >= key.left && at.x <= key.right && at.y >= key.top && at.y <= key.bottom;
        }
        if (e.kind == PrAppEventKind_PointerDown) {
            view.help.fingerOnClose = onKey;
        } else if (e.kind == PrAppEventKind_PointerUp && view.help.fingerOnClose && onKey) {
            view.help.fingerOnClose = false;
            dismissModal(view, ui);
        } else {
            view.help.fingerOnClose = false;
        }
        return true;
    }
    default:
        return true;    // a key up, text, a paste, a press, a drop: nothing under the sheet takes it
    }
}

void buildWindow(View& view, PrKit* kit, PrLayoutNode parent) {
    view.textFields.clear();
    view.pictureLoads.poll();   // the pictures loaded off the frame thread since the last round, taken in
    Builder b{view, kit, kit->ui, kit->tree, *view.look, *view.model, {}};
    b.build(parent);
    b.roundPopups();
}

} // namespace nexus

namespace nexus {

NativeCommand nativeCommand(std::string_view draft) {
    std::vector<std::string_view> words;
    for (std::size_t at = 0; at < draft.size();) {
        const auto start = draft.find_first_not_of(" \t\r\n", at);
        if (start == draft.npos) break;
        const auto end = std::min(draft.find_first_of(" \t\r\n", start), draft.size());
        words.push_back(draft.substr(start, end - start));
        if (words.size() > 2) return NativeCommand::None;
        at = end;
    }
    if (words.size() == 1 && words[0] == "/stop") return NativeCommand::Stop;
    if (words.size() == 2 && words[0] == "/stop" && words[1] == "all") return NativeCommand::StopAll;
    if (words.size() == 1 && words[0] == "/restart") return NativeCommand::RestartAI;
    return NativeCommand::None;
}

float tabletEdge(const View& view) {
    return view.idiom == "pad" ? std::max(0.f, view.windowApp.surface.ui.tablet_edge) : 0.f;
}

float promptWidthFor(const View& view, float windowWidth) {
    const float edge = tabletEdge(view);
    if (edge <= 0 || windowWidth <= 2 * edge) return view.windowApp.surface.prompt.width;
    return 100 * (windowWidth - 2 * edge) / windowWidth;
}

void View::dropImage(const ImageRef& ref) {
    pictures.erase(ref);
}

void View::keepSentPicture(std::size_t tab, std::string path, std::shared_ptr<const std::string> bytes) {
    SentPicture sent;
    std::string why;
    if (!bytes || !checkImage(*bytes, &sent.facts, &why) || sent.facts.width == 0 || sent.facts.height == 0) return;
    // The paste's own picture, held from here, so that its load is the one the bubble draws whenever it first draws it.
    sent.picture = pictureLoads.held(bytes);
    sent.bytes = std::move(bytes);
    sent.order = ++sentPictureCount;
    sentPictures[{tab, std::move(path)}] = std::move(sent);
    while (sentPictures.size() > kMaxSentPictures) {
        auto oldest = std::min_element(sentPictures.begin(), sentPictures.end(),
            [](const auto& a, const auto& b) { return a.second.order < b.second.order; });
        sentPictures.erase(oldest);
    }
}

void View::forgetSending(std::size_t tab, const std::string& text) {
    for (std::size_t start = 0; start <= text.size();) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        sentPictures.erase({tab, text.substr(start, end - start)});
        start = end + 1;
    }
}

View::~View() {
    // The loads realize in the window's texture cache: none may still run once the pictures go.
    pictureLoads.finish();
}

// ---------------------------------------------------------------------------------------------------------------------
// PictureLoads

struct PictureLoads::Inbox {
    std::mutex lock;
    std::condition_variable idle;
    std::vector<Done> done;
    std::size_t running = 0;
};

PictureLoads::PictureLoads() : inbox_(std::make_shared<Inbox>()) {}

PictureLoads::~PictureLoads() {
    finish();
    std::lock_guard<std::mutex> hold(inbox_->lock);
    for (auto& d : inbox_->done) prTextureSourceRelease(d.source);
    inbox_->done.clear();
}

PictureLoads::Handle PictureLoads::want(const std::shared_ptr<const std::string>& bytes, PrTextureCache* textures) {
    if (!bytes) return nullptr;
    if (const auto it = held_.find(bytes.get()); it != held_.end()) {
        if (auto held = it->second.lock()) return held;
        held_.erase(it);
    }
    auto picture = std::make_shared<Picture>();
    picture->bytes = bytes;
    picture->id = ++started_;
    held_[bytes.get()] = picture;
    loading_[picture->id] = picture;
    // Counted from here until the job is let go, run or not (a test's runner may drop it unrun), so that finish()
    // waits for every load that may still touch the cache.
    struct Ticket {
        std::shared_ptr<Inbox> inbox;
        explicit Ticket(std::shared_ptr<Inbox> in) : inbox(std::move(in)) {
            std::lock_guard<std::mutex> hold(inbox->lock);
            ++inbox->running;
        }
        ~Ticket() {
            {
                std::lock_guard<std::mutex> hold(inbox->lock);
                --inbox->running;
            }
            inbox->idle.notify_all();
        }
    };
    // Off the frame thread: the source opened (its header read, its bytes copied) and realized in the cache, which with
    // no task pool decodes the image and puts it on the device inside this ask, on this thread. The ask is the one a
    // layout's image makes at any size (layout_paint.cpp imageBrush: Encoded, with levels where it minifies; full detail
    // here, so the texture serves every size the picture is drawn at).
    auto job = [inbox = inbox_, ticket = std::make_shared<Ticket>(inbox_), bytes, textures, id = picture->id, wake = wake] {
        Done done{id, nullptr, {}};
        const PrImageCodecSet* codecs = replyImageCodecs();
        const PrStatus status = codecs ? prImageTextureSourceOpenBytes(
            {reinterpret_cast<const uint8_t*>(bytes->data()), bytes->size()}, codecs, nullptr, PrImageTextureColor_Srgb,
            &done.source) : PrStatus_NotSupported;
        if (status != PrStatus_Ok || done.source == nullptr) {
            const auto name = prStatusName(status);
            done.error.assign(name.data, name.size);
            prTextureSourceRelease(done.source);
            done.source = nullptr;
        } else if (textures != nullptr) {
            PrTextureRegion region{};
            prTextureCacheRealize(textures, done.source, prTextureCacheAskEncoded(PrTextureCacheFlag_Levels), &region);
        }
        {
            std::lock_guard<std::mutex> hold(inbox->lock);
            inbox->done.push_back(std::move(done));
        }
        if (wake) wake();
    };
    if (runner) runner(std::move(job));
    else std::thread(std::move(job)).detach();
    return picture;
}

PictureLoads::Handle PictureLoads::held(const std::shared_ptr<const std::string>& bytes) const {
    if (!bytes) return nullptr;
    const auto it = held_.find(bytes.get());
    return it != held_.end() ? it->second.lock() : nullptr;
}

void PictureLoads::poll() {
    std::vector<Done> done;
    {
        std::lock_guard<std::mutex> hold(inbox_->lock);
        if (inbox_->done.empty()) return;
        done.swap(inbox_->done);
    }
    for (auto& d : done) {
        const auto it = loading_.find(d.id);
        auto picture = it != loading_.end() ? it->second.lock() : nullptr;
        if (it != loading_.end()) loading_.erase(it);
        if (!picture) {
            prTextureSourceRelease(d.source);     // nothing holds it any more
            continue;
        }
        picture->done = true;
        picture->source = d.source;
        picture->error = std::move(d.error);
    }
}

void PictureLoads::finish() {
    std::unique_lock<std::mutex> hold(inbox_->lock);
    inbox_->idle.wait(hold, [&] { return inbox_->running == 0; });
}

} // namespace nexus
