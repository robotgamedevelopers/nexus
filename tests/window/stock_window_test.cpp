// The window that a client with no applied policy bundle draws (a new install, the iPad) is the window the shipped
// profile draws on a desktop where it was applied: the stock Starlark client policy (policy/native defaults) runs with
// the shipped policy/rules/config.json. Checked through the window's own reading of the policy (window_app.h), for the
// tabs of a server with the sprint tab and two AIs: the tab titles are Dashboard and the AIs' names capitalised, and
// the account menu is centred, not in the tab. Built for the desktop (tests/window) and for iOS (tests/ios), where it
// runs on a simulator. Pure logic: no files, no clock, no network.

#include <cstdio>
#include <string>
#include <vector>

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

} // namespace

int main() {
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
    const auto& stock = window.transcriptStyle;
    CHECK(!stock.hideModeFoldsPeerTalk);
    using nexus::EntryKind;
    CHECK(stock.hideModeHides(EntryKind::Tool, "build", false));
    CHECK(stock.hideModeHides(EntryKind::Bus, "report", false));
    CHECK(!stock.hideModeHides(EntryKind::AI, "report", false));
    CHECK(!stock.hideModeHides(EntryKind::Person, "/info", false));
    CHECK(!stock.hideModeHides(EntryKind::Notice, "Session info", false));

    // The same text can be background noise or part of a command answer. The server's mark
    // takes precedence over both kinds of filter on desktop and on the phone.
    const auto checkAnswer = [](const nexus::TranscriptStyle& style) {
        nexus::Entry notice{EntryKind::Notice, "Signed in to example"};
        CHECK(!style.showsNotice(notice));
        notice.answer = true;
        CHECK(style.showsNotice(notice));
        CHECK(!style.hideModeHides(notice.kind, notice.text, notice.answer));
        notice.answer = false;
        notice.compaction = true;
        CHECK(style.showsNotice(notice));
    };
    checkAnswer(stock);
    nexus::TranscriptStyle custom;
    std::string why;
    CHECK(nexus::readTranscriptStyleJson(
        R"({"show_notices":false,"hide_mode":{"kinds":["bus","notice"],"peer_talk":"fold"}})", custom, why));
    CHECK(custom.hideModeFoldsPeerTalk);
    CHECK(!custom.hideModeHides(EntryKind::Tool, "build", false));
    CHECK(custom.hideModeHides(EntryKind::Notice, "Session info", false));
    checkAnswer(custom);
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("stock window: the shipped profile's tabs and account menu\n");
    return 0;
}
