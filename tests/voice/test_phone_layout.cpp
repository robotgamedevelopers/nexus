// The iPhone's AI page as laid out (src/view.cpp phoneBack, buildWindow), through the window's offscreen frame
// (src/offscreen.h): the AI's title centred on the window's width whatever the back chevron's, a long one shortened
// with an ellipsis to the room both sides of the chevron leave, and the prompt's rounded box inside the room the
// window has (the screen less its safe area and the keyboard, keyboard_room.h contentBox), and the prompt's focus and
// the keyboard still over frames with no input. Pure: made-up time, no window.

#include <cmath>
#include <vector>
#include <cstdio>
#include <string>

#include "pr/font_set.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/font_select.h"
#endif
#include "pr/layout_query.h"
#include "pr/ui.h"
#include "pr/text_font.h"

#include "pr/app_input.h"

#include "keyboard_room.h"
#include "model.h"
#include "offscreen.h"
#include "view.h"

namespace {

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

constexpr float kWidth = 402, kHeight = 874;  // an iPhone 17 Pro, in points

PrRect boundsOf(nexus::OffscreenFrame& off, PrLayoutNode node) {
    return prLayoutRectToPx(prLayoutNodeBounds(off.kit()->tree, node, PrLayoutCoordinates_Viewport));
}

struct Page {
    nexus::Model model;
    nexus::Look look;
    nexus::View view;
    explicit Page(const std::string& name) : model({{name, ""}}) {
        view.model = &model;
        view.look = &look;
        view.idiom = "phone";
        view.phoneMenu = false;
        view.windowApp.panels = {nexus::Panel::Back, nexus::Panel::Transcript, nexus::Panel::Prompt};
        view.windowApp.surface.showTabs = false;
        view.windowApp.surface.tabTitles = {name};
        model.select_tab(0);
    }
};

// What a title case expects: shown whole, shortened, or whichever its width on this system's font gives (a name that fits
// SF Pro's widths, the iPhone's, can be wider than the room in DejaVu Sans, Linux's default face).
enum class Fits { Whole, Shortened, ByItsWidth };

void theTitleIsCentredOnTheWindow(PrFontSet* fonts, const std::string& name, Fits fits) {
    // The title's whole width, laid out on a window wide enough for any of these names, so it is never shortened.
    float wholeWidth = 0;
    {
        Page wide(name);
        nexus::OffscreenFrame off(wide.view, fonts, PrVec2{8 * kWidth, kHeight}, 3, false);
        for (int i = 0; i < 6; ++i)
            off.frame();
        CHECK(wide.view.phoneTitleShown == name);
        const PrRect whole = boundsOf(off, wide.view.phoneTitle);
        wholeWidth = whole.right - whole.left;
    }
    Page page(name);
    nexus::OffscreenFrame off(page.view, fonts, PrVec2{kWidth, kHeight}, 3, false);
    for (int i = 0; i < 6; ++i)
        off.frame();
    // The room the title has: the title room's width less the chevron's clearance on both sides.
    const float roomWidth = prLayoutUnitToPx(prLayoutNodeContainingInlineSize(off.kit()->tree, page.view.phoneTitle));
    CHECK(roomWidth > 0 && roomWidth < kWidth);
    const bool shortened = wholeWidth > roomWidth + 0.5f;
    if (fits != Fits::ByItsWidth) CHECK(shortened == (fits == Fits::Shortened));  // the case is what it says on any face
    CHECK(page.view.phoneTitle != kPrLayoutNodeNone);
    CHECK(page.view.phoneBackButton != kPrLayoutNodeNone);
    const PrRect title = boundsOf(off, page.view.phoneTitle);
    const PrRect back = boundsOf(off, page.view.phoneBackButton);
    const float centre = (title.left + title.right) / 2;
    const PrRect room = boundsOf(off, page.view.phoneTitleRoom);
    if (std::fabs((title.left + title.right) / 2 - kWidth / 2) > 1 || title.left < back.right)
        std::fprintf(stderr, "  %s -> '%s': title %.1f..%.1f, back %.1f..%.1f, room %.1f..%.1f\n", name.c_str(),
                 page.view.phoneTitleShown.c_str(), title.left, title.right, back.left, back.right, room.left, room.right);
    if (std::fabs(centre - kWidth / 2) > 1)
        if (std::fabs((title.left + title.right) / 2 - kWidth / 2) > 1 || title.left < back.right)
        std::fprintf(stderr, "  %s: the title's centre is %.1f, the window's %.1f\n", name.c_str(), centre, kWidth / 2);
    CHECK(std::fabs(centre - kWidth / 2) <= 1);
    CHECK(title.left >= back.right);  // the chevron never covers the title
    CHECK(title.right <= kWidth - (back.right));  // the same room on the other side
    const bool ellipsis = page.view.phoneTitleShown.size() >= 3 &&
        page.view.phoneTitleShown.compare(page.view.phoneTitleShown.size() - 3, 3, "…") == 0;
    CHECK(ellipsis == shortened);
    if (!shortened) CHECK(page.view.phoneTitleShown == name);
    if (shortened) CHECK(title.right - title.left <= roomWidth + 0.5f);  // shortened to the room, not past it
}

// The iPhone's safe area, upright: the status bar and the home indicator.
constexpr PrAppInsets kSafe{62, 0, 34, 0};

// The box the window is built in for a keyboard whose top is at keyboardTop (0: none), as main_ios.cpp works it out.
PrVec2 roomFor(float keyboardTop) {
    const PrVec2 extent{kWidth, kHeight};
    const PrRect shown = keyboardTop > 0 ? PrRect{0, keyboardTop, kWidth, kHeight} : PrRect{};
    return nexus::contentBox(extent, kSafe, nexus::roomAboveKeyboard(extent, kSafe, shown, false));
}

// The AI's page laid out in the box the window has (FrameHost::buildAbove gives the window that box): the prompt's
// rounded box ends at its foot, never under the home indicator or the keyboard.
void thePromptIsInTheRoomLeft(PrFontSet* fonts, float keyboardTop) {
    Page page("Johnny Grok");
    const PrVec2 box = roomFor(keyboardTop);
    nexus::OffscreenFrame off(page.view, fonts, box, 3, false);
    for (int i = 0; i < 6; ++i)
        off.frame();
    CHECK(page.view.promptBox != kPrLayoutNodeNone);
    const PrRect prompt = boundsOf(off, page.view.promptBox);
    if (prompt.bottom > box.y + 0.5f || prompt.bottom < box.y - 60)
        std::fprintf(stderr, "  the prompt's box ends at %.1f, the room at %.1f\n", prompt.bottom, box.y);
    CHECK(prompt.bottom <= box.y + 0.5f);  // never under the home indicator or the keyboard
    CHECK(prompt.bottom >= box.y - 60);    // and at the foot of the room, not floating up the page
}

// The prompt's microphone is a button inside the rounded box: a press on it is its own, never moved into the text as a
// press on the box's margin is (routePromptPointer), or dictation could never start.
void theMicrophoneTakesItsPress(PrFontSet* fonts) {
    Page page("Johnny");
    nexus::VoicePanel voice;
    int presses = 0;
    voice.press = [&] { ++presses; };
    page.view.voice = &voice;
    page.view.windowApp.surface.voiceMic = true;
    nexus::OffscreenFrame off(page.view, fonts, PrVec2{kWidth, kHeight}, 3, false);
    for (int i = 0; i < 4; ++i)
        off.frame();
    CHECK(page.view.promptMic != kPrLayoutNodeNone);
    const PrRect mic = boundsOf(off, page.view.promptMic);
    const PrRect box = boundsOf(off, page.view.promptBox);
    CHECK(mic.left >= box.left && mic.right <= box.right && mic.top >= box.top && mic.bottom <= box.bottom);
    PrAppEvent down{};
    down.kind = PrAppEventKind_PointerDown;
    down.pointer.button = 0;
    down.pointer.position = {(mic.left + mic.right) / 2, (mic.top + mic.bottom) / 2};
    CHECK(!nexus::routePromptPointer(page.view, off.ui(), down));
    // A press on the box's own margin, left of the text, still goes into the text.
    down.pointer.position = {box.left + 2, (box.top + box.bottom) / 2};
    CHECK(nexus::routePromptPointer(page.view, off.ui(), down));
    (void)presses;
}

// An AI's page on the phone over 120 frames with no input after one tap in the prompt: the prompt keeps the focus and
// the text input (PrAppOutput.hasTextInput, which raises the keyboard) starts once; neither changes again on its own,
// frame after frame (the flicker it once had). The window's box above the
// keyboard is tests/window/test_keyboard_frames.cpp's, on the frame code main_ios.cpp runs.
void theKeyboardHoldsStill(PrFontSet* fonts) {
    Page page("Johnny");
    nexus::VoicePanel voice;
    voice.press = [] {};
    page.view.voice = &voice;
    page.view.windowApp.surface.voiceMic = true;
    page.view.windowApp.surface.focusPrompt = false;
    nexus::OffscreenFrame off(page.view, fonts, roomFor(0), 3, false);
    for (int i = 0; i < 3; ++i)
        off.frame();
    CHECK(page.view.prompt != kPrLayoutNodeNone);
    prUiSetFocus(off.ui(), page.view.prompt);  // the person's tap
    int focusChanges = 0, keyboardChanges = 0;
    bool focused = true, editing = false;
    for (int i = 0; i < 120; ++i) {
        off.frame();
        const bool nowFocused = prUiFocus(off.ui()) == page.view.prompt && page.view.prompt != kPrLayoutNodeNone;
        const bool nowEditing = prUiOutput(off.ui()).hasTextInput;
        focusChanges += nowFocused != focused;
        keyboardChanges += nowEditing != editing;
        focused = nowFocused;
        editing = nowEditing;
    }
    if (focusChanges > 0 || keyboardChanges > 1)
        std::fprintf(stderr, "  over 120 frames the focus changed %d times and the text input %d\n", focusChanges,
                     keyboardChanges);
    CHECK(focusChanges == 0);
    CHECK(keyboardChanges <= 1);  // up once, after the tap
    CHECK(editing && focused);
}

// The list of AIs on the phone shares one left edge, as everything in nexus aligns left: each row and its name start at
// the same x near the screen's left, however long the name, never centred one under another; the policy's own rows
// after them (Hide mode) too.
void theListAlignsLeft(PrFontSet* fonts) {
    nexus::Model model({{"Jo", ""}, {"Margaret", ""}, {"Maximiliana", ""}});
    nexus::Look look;
    nexus::View view;
    view.model = &model;
    view.look = &look;
    view.idiom = "phone";
    view.phoneMenu = true;
    view.windowApp.panels = {nexus::Panel::Back, nexus::Panel::Transcript, nexus::Panel::Prompt};
    view.windowApp.surface.showTabs = false;
    view.windowApp.surface.tabTitles = {"Jo", "Margaret", "Maximiliana"};
    nexus::OffscreenFrame off(view, fonts, PrVec2{kWidth, kHeight}, 3, false);
    for (int i = 0; i < 6; ++i)
        off.frame();
    CHECK(view.menuContent != kPrLayoutNodeNone);
    const PrLayoutTree* tree = off.kit()->tree;
    std::vector<PrRect> rows, names;
    for (PrLayoutNode n = prLayoutNodeFirstChild(tree, view.menuContent); n != kPrLayoutNodeNone;
         n = prLayoutNodeNextSibling(tree, n)) {
        rows.push_back(boundsOf(off, n));
        const PrLayoutNode name = prLayoutNodeFirstChild(tree, n);
        if (name != kPrLayoutNodeNone) names.push_back(boundsOf(off, name));
    }
    CHECK(rows.size() == 4);    // the three AIs, then the stock policy's Hide mode row (menu_rows), on the same edge
    CHECK(names.size() == rows.size());
    for (std::size_t i = 0; i < rows.size() && i < names.size(); ++i) {
        if (std::fabs(rows[i].left - rows[0].left) > 0.5f || std::fabs(names[i].left - names[0].left) > 0.5f)
            std::fprintf(stderr, "  row %zu starts at %.1f (name %.1f), row 0 at %.1f (name %.1f)\n", i, rows[i].left,
                         names[i].left, rows[0].left, names[0].left);
        CHECK(std::fabs(rows[i].left - rows[0].left) <= 0.5f);
        CHECK(std::fabs(names[i].left - names[0].left) <= 0.5f);
    }
    if (!names.empty()) CHECK(names[0].left < kWidth / 6);  // at the left, not centred
}

// The text leaf under `node` whose text starts with `text`, or none.
PrLayoutNode leafOf(PrLayoutTree* tree, PrLayoutNode node, std::string_view text) {
    if (node == kPrLayoutNodeNone) return kPrLayoutNodeNone;
    if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
        const PrStringView t = prLayoutNodeText(tree, node);
        return t.data && std::string_view(t.data, t.size).starts_with(text) ? node : kPrLayoutNodeNone;
    }
    for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
        if (const auto found = leafOf(tree, n, text)) return found;
    return kPrLayoutNodeNone;
}

// The boxes a text leaf's lines take, top to bottom.
std::vector<PrRect> linesOf(PrLayoutTree* tree, PrLayoutNode leaf) {
    const auto length = uint32_t(prLayoutNodeText(tree, leaf).size);
    std::vector<PrLayoutRect> boxes(prLayoutNodeTextRangeBoxes(tree, leaf, 0, length, PrLayoutCoordinates_Viewport, nullptr, 0));
    prLayoutNodeTextRangeBoxes(tree, leaf, 0, length, PrLayoutCoordinates_Viewport, boxes.data(), uint32_t(boxes.size()));
    std::vector<PrRect> lines;
    for (const auto& b : boxes) lines.push_back(prLayoutRectToPx(b));
    return lines;
}

// A code line too long for the phone's width wraps inside its code: its indent stays on its line, never a line of
// spaces alone with the code at the left edge below it, and its next line hangs in from the block's left edge.
// Plants: the indent wraps with the code; no hanging indent.
void aLongCodeLineKeepsItsIndent(PrFontSet* fonts) {
    Page page("Ada");
    const std::string code = "pending_.append(chunk.substr(0, newline_position_in_the_chunk));";
    page.model.append(0, nexus::Entry{nexus::EntryKind::AI, "```\nvoid f() {\n                " + code + "\n}\n```"});
    nexus::OffscreenFrame off(page.view, fonts, PrVec2{kWidth, kHeight}, 3, false);
    for (int i = 0; i < 6; ++i)
        off.frame();
    PrLayoutTree* tree = off.kit()->tree;
    const PrLayoutNode root = prLayoutTreeRoot(tree);
    const auto indent = leafOf(tree, root, std::string(16, ' '));
    const auto line = leafOf(tree, root, code);
    const auto first = leafOf(tree, root, "void f()");
    CHECK(indent != kPrLayoutNodeNone && line != kPrLayoutNodeNone && first != kPrLayoutNodeNone);
    if (!indent || !line || !first) return;
    const auto indentBoxes = linesOf(tree, indent), codeBoxes = linesOf(tree, line), firstBoxes = linesOf(tree, first);
    CHECK(!indentBoxes.empty() && codeBoxes.size() >= 2 && !firstBoxes.empty());
    if (indentBoxes.empty() || codeBoxes.size() < 2 || firstBoxes.empty()) return;
    const float edge = firstBoxes.front().left;                    // the block's left edge, where "void" starts
    if (std::fabs(codeBoxes.front().top - indentBoxes.front().top) > 0.5f || codeBoxes[1].left < edge + 8)
        std::fprintf(stderr, "  indent top %.1f, code top %.1f left %.1f, next line left %.1f, edge %.1f\n",
                     indentBoxes.front().top, codeBoxes.front().top, codeBoxes.front().left, codeBoxes[1].left, edge);
    CHECK(std::fabs(codeBoxes.front().top - indentBoxes.front().top) <= 0.5f);   // the code starts on its indent's line
    CHECK(codeBoxes.front().left > edge + 40);                                    // after the indent, not at the edge
    CHECK(codeBoxes[1].left >= edge + 8);                                         // the next line hangs in
}

} // namespace

int main() {
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    prFontSetSetSystem(fonts, system);
    prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
    theTitleIsCentredOnTheWindow(fonts, "Johnny Grok", Fits::ByItsWidth);  // whole in SF Pro, shortened in DejaVu Sans
    theTitleIsCentredOnTheWindow(fonts, "Jo", Fits::Whole);
    theTitleIsCentredOnTheWindow(fonts, "Maximiliana Wolkenstein-Hohenberg of the Northern Reach", Fits::Shortened);
    theKeyboardHoldsStill(fonts);
    theMicrophoneTakesItsPress(fonts);
    thePromptIsInTheRoomLeft(fonts, 0);
    thePromptIsInTheRoomLeft(fonts, 538);
    aLongCodeLineKeepsItsIndent(fonts);
    theListAlignsLeft(fonts);
    prFontSetDestroy(fonts);
    prFontSystemDestroy(system);
    if (failures) {
        std::fprintf(stderr, "%d phone-layout check(s) failed\n", failures);
        return 1;
    }
    std::printf("phone_layout: all checks passed\n");
    return 0;
}
