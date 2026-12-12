// The window that a client with no applied policy bundle draws (a new install, the iPad) is the window the shipped
// profile draws on a desktop where it was applied: the stock Starlark client policy (policy/native defaults) runs with
// the shipped policy/rules/config.json. Checked through the window's own reading of the policy (window_app.h), for the
// tabs of a server with the sprint tab and two AIs: the tab titles are Dashboard and the AIs' names capitalised, and
// the account menu is centred, not in the tab. Built for the desktop (tests/window) and for iOS (tests/ios), where it
// runs on a simulator. Pure logic: no files, no clock, no network.

#include <cstdio>
#include <string>
#include <vector>

#include "help_sheet.h"
#include "joined_shape.h"
#include "policy/host.h"
#include "window_app.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::string joined(const std::vector<std::string>& titles) {
    std::string out;
    for (const auto& title : titles) out += (out.empty() ? "" : ", ") + title;
    return out;
}

// A profile that omits a member must still get the old native value. In particular,
// an older bundle did not ask for today's compact strip, prompt or scanner timing.
// Keep the calculations here so a one-ulp change in geometry is visible too.
void checkFallbacks() {
    using namespace nexus;
    AccountSurface previous;
    CHECK(readSurfaceFrom(R"({"tab_style":{"tab_height":44},"prompt_style":{"width":90}})", previous));
    CHECK(previous.tabs.tabHeight == 44 && previous.prompt.width == 90);
    CHECK(readSurfaceFrom(R"({"tab_style":{"fill":"#123456"}})", previous));
    CHECK(previous.tabs.fill == 0x123456 && previous.tabs.tabHeight == 45.5f && previous.prompt.width == 82);
    TranscriptStyle older;
    std::string why;
    CHECK(readTranscriptStyleJson(R"({"compaction":{"running":"Waiting"}})", older, why));
    CHECK(older.compaction.running == "Waiting" && older.compaction.fill == 0x1479b0);
    CHECK(older.scannerGap == 0.15f * 28 && older.glyphSeconds == 0.4f);

    const AccountSurface surface;
    const auto& tabs = surface.tabs;
    CHECK(tabs.fill == 0x1b1b1b && tabs.height == 3.1f * 28 - 6 && tabs.tabHeight == 1.75f * 26);
    CHECK(surface.prompt.width == 82 && surface.prompt.height == 2.9f * 28);
    CHECK(surface.prompt.caretSeconds == 1.5f && surface.prompt.caretMotion == Motion::Ease);
    CHECK(surface.accountMenu.mark == "✓" && surface.accountMenu.rowHeight == 44);
    CHECK(JoinStyle{}.anchorRadius == 8 && JoinStyle{}.joinRadius == 10);
    CHECK(surface.hideWhenAppsOpen == std::vector<std::string>{"com.blacktree.Quicksilver"});
    CHECK(surface.copyChirp.startHz == 1600 && surface.copyChirp.endHz == 480 &&
          surface.copyChirp.durationMs == 32 && surface.copyChirp.gain == 0.04f);
    CHECK(surface.selectChirp.gain == 0 && surface.selectChirp.startHz == 440);
    const auto& names = surface.clockNames;
    CHECK(names.weekdays.front() == "Sun" && names.weekdays.back() == "Sat");
    CHECK(names.months.front() == "Jan" && names.months.back() == "Dec" && names.pm == "PM");

    const TranscriptStyle transcript;
    CHECK(transcript.ink == 0xf3f3f3 && transcript.personInk == transcript.ink);
    CHECK(transcript.captionPaddingX == 1.07f * 28 / 2 && transcript.captionPaddingY == 0.3f * 28);
    CHECK(transcript.goalMaxWidthFraction == 1.f / 3 && transcript.replyWidth == 100.f / 1.5f);
    CHECK(transcript.scannerMotion == Motion::Ease && transcript.scannerEase == 1.f / 30);
    CHECK((transcript.scannerCurve == MotionCurve{{0, 0}, {0.5, 1}, {1, 0}}));
    CHECK((transcript.hideModeKinds == std::vector<EntryKind>{EntryKind::Tool, EntryKind::Bus}));
    CHECK(transcript.hiddenNoticeFragments.empty() && transcript.hidesTool("Agent: check"));
    CHECK(transcript.compaction.ink == 0xffffff && transcript.compaction.running == "Compacting…");
    CHECK(MessageCardStyle{}.fill == 0xffffff && MessageCardStyle{}.ink == 0);
    CHECK(ModalSpec{}.acceptCue == "confirm" && ModalSpec{}.titleCentred);
    const HelpSheet sheet;
    CHECK(sheet.layout.titleSize == 36 && sheet.layout.maxColumns == 4 && sheet.dim == 0.5f);
    CHECK((sheet.colors.background == PrColor{0.047f, 0.059f, 0.075f, 1}));
}

} // namespace

int main() {
    checkFallbacks();
    nexus::policy::Host host("client");
    nexus::WindowApplication window;
    const std::string ui = R"({"tabs":[)"
        R"({"kind":"dashboard","label":"fleet board","group":"","type":""},)"
        R"({"kind":"ai","label":"rowan","group":"","type":""},)"
        R"({"kind":"ai","label":"stella","group":"","type":""}],)"
        R"("dismissed":false,"help_visible":false,"draft":"","logout":false})";
    window.update(host, "ai", "", true, false, 1, 3, "", {}, false, {}, ui);
    // A dashboard's tab shows its own name, as the server gives it; an AI's is capitalised.
    const std::vector<std::string> expected{"fleet board", "Rowan", "Stella"};
    if (window.surface.tabTitles != expected)
        std::fprintf(stderr, "tab titles: [%s], expected [%s]\n", joined(window.surface.tabTitles).c_str(),
            joined(expected).c_str());
    CHECK(window.surface.tabTitles == expected);
    CHECK(window.centeredAccounts);
    // The scanner's afterglow (scanner_glow.h): the shipped decay is the slow one the render path consumes.
    if (window.surface.ui.scanner_decay_seconds != 0.35f)
        std::fprintf(stderr, "scanner_decay_seconds: %.2f, expected 0.35\n", double(window.surface.ui.scanner_decay_seconds));
    CHECK(window.surface.ui.scanner_decay_seconds == 0.35f);
    // The glow round the cursors and the scanner's lamps (view.cpp glowShadows, scannerLamp): the shipped profile's.
    CHECK(window.surface.ui.scanner_glow_radius == 9 && window.surface.ui.scanner_glow_strength == 0.75f);
    CHECK(window.surface.ui.scanner_core == 0.7f);
    // The scanner's motion between its keyframes is a setting, shipped eased (window.star scanner_motion).
    CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Ease);
    CHECK(window.surface.prompt.caretMotion == nexus::Motion::Ease);
    CHECK(window.surface.ui.cursor_glow_radius == 6 && window.surface.ui.cursor_glow_strength == 0.5f);
    // The compact header (t-compact-header): shipped 52-point strip with 42-point pills (5 points top and bottom).
    CHECK(window.surface.tabs.height == 52.f);
    CHECK(window.surface.tabs.tabHeight == 42.f);
    // Hide mode shows an AI's prose in peer-opened turns by default (transcript_style.hide_mode.peer_talk = "show").
    CHECK(!window.transcriptStyle.hideModeFoldsPeerTalk);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("stock window: the shipped profile's tabs and account menu\n");
    return 0;
}
