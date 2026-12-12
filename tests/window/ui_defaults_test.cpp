// The golden file is this program's stdout built against db87c4c8 (desktop)
// with that revision's cmake/ui_defaults.cmake and src headers. No policy
// invocation: compare native initializers before a window has an answer.
// Pass the golden file to compare or no argument to print the complete record.
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

#include "help_sheet.h"
#include "joined_shape.h"
#include "window_app.h"

namespace {
std::string dump() {
    using namespace nexus;
    std::ostringstream out;
    out << std::setprecision(15); // round trips every float, including the old geometry calculations
#define FIELD(record, member) out << #record " " #member " " << record.member << '\n'

    const PromptStyle prompt_style{};
    FIELD(prompt_style, fill);
    FIELD(prompt_style, border);
    FIELD(prompt_style, ink);
    FIELD(prompt_style, selection);
    FIELD(prompt_style, width);
    FIELD(prompt_style, radius);
    FIELD(prompt_style, paddingX);
    FIELD(prompt_style, height);
    FIELD(prompt_style, gap);
    FIELD(prompt_style, maxLines);
    FIELD(prompt_style, caretInk);
    FIELD(prompt_style, textPeak);
    FIELD(prompt_style, caretPeak);
    FIELD(prompt_style, caretAspect);
    FIELD(prompt_style, caretGap);
    FIELD(prompt_style, caretOffsetY);
    FIELD(prompt_style, caretHeight);
    FIELD(prompt_style, caretRadius);
    FIELD(prompt_style, caretSeconds);
    FIELD(prompt_style, caretHold);
    FIELD(prompt_style, caretFallRatio);
    FIELD(prompt_style, bold);

    const MessageCardStyle message_card{};
    FIELD(message_card, fill);
    FIELD(message_card, ink);
    FIELD(message_card, emailInk);
    FIELD(message_card, textSize);
    FIELD(message_card, radius);
    FIELD(message_card, backdropOpacity);
    FIELD(message_card, sideExtension);
    FIELD(message_card, verticalExtension);
    FIELD(message_card, selectorWidthEm);
    FIELD(message_card, askWidthEm);
    FIELD(message_card, rowHeight);
    FIELD(message_card, rowGap);
    FIELD(message_card, headingGap);
    FIELD(message_card, visibleRows);
    FIELD(message_card, emailWeight);
    FIELD(message_card, unselectedWeight);
    FIELD(message_card, selectedRadius);
    FIELD(message_card, selectedOpacity);
    FIELD(message_card, selectedFill);
    FIELD(message_card, selectedInk);

    const TranscriptStyle transcript_style{};
    FIELD(transcript_style, fill);
    FIELD(transcript_style, ink);
    FIELD(transcript_style, personInk);
    FIELD(transcript_style, busInk);
    FIELD(transcript_style, codeFill);
    FIELD(transcript_style, codePadding);
    FIELD(transcript_style, codeRadius);
    FIELD(transcript_style, codeSizeOffset);
    FIELD(transcript_style, codeBackground);
    FIELD(transcript_style, switchEmailInk);
    FIELD(transcript_style, noticeInk);
    FIELD(transcript_style, statusInk);
    FIELD(transcript_style, radius);
    FIELD(transcript_style, pendingOutlineWidth);
    FIELD(transcript_style, sentOutlineWidth);
    FIELD(transcript_style, pendingDashSeconds);
    FIELD(transcript_style, pendingTextPulse);
    FIELD(transcript_style, pendingTextSeconds);
    FIELD(transcript_style, modalOutlineWidth);
    FIELD(transcript_style, modalPulseSlowdown);
    FIELD(transcript_style, disconnectedOutlineStill);
    FIELD(transcript_style, idleAnimations);
    FIELD(transcript_style, batteryAnimationIdleSeconds);
    FIELD(transcript_style, goalOutlineWidth);
    FIELD(transcript_style, goalPadding);
    FIELD(transcript_style, goalMaxWidthFraction);
    FIELD(transcript_style, goalMaxHeightFraction);
    FIELD(transcript_style, goalInk);
    FIELD(transcript_style, captionPaddingX);
    FIELD(transcript_style, captionPaddingY);
    FIELD(transcript_style, toolGap);
    FIELD(transcript_style, toolChevron);
    FIELD(transcript_style, toolChevronSize);
    FIELD(transcript_style, toolChevronGap);
    FIELD(transcript_style, toolChevronInk);
    FIELD(transcript_style, workLines);
    FIELD(transcript_style, sentOutlineInk);
    FIELD(transcript_style, showNotices);
    FIELD(transcript_style, hideModeFoldsPeerTalk);
    FIELD(transcript_style, showTools);
    FIELD(transcript_style, personBold);
    FIELD(transcript_style, personHeadingsAsPrompt);
    FIELD(transcript_style, glyphPeak);
    FIELD(transcript_style, glyphSeconds);
    FIELD(transcript_style, glyphStagger);
    FIELD(transcript_style, personFlashPeak);
    FIELD(transcript_style, personFlashSeconds);
    FIELD(transcript_style, replyWidth);
    FIELD(transcript_style, replyMeasure);
    FIELD(transcript_style, highlightEnergy);
    FIELD(transcript_style, highlightSeconds);
    FIELD(transcript_style, flashSeconds);
    FIELD(transcript_style, scannerPause);
    FIELD(transcript_style, scannerEase);
    FIELD(transcript_style, scannerFade);
    FIELD(transcript_style, scannerGap);
    FIELD(transcript_style, scannerSeconds);
    FIELD(transcript_style, scannerPeak);
    FIELD(transcript_style, scannerPulseFloor);
    FIELD(transcript_style, scannerNudgePeak);
    FIELD(transcript_style, scannerNudgeSeconds);
    FIELD(transcript_style, scannerNudgeDarkSeconds);
    FIELD(transcript_style, scannerCountHold);
    FIELD(transcript_style, listItemGapLines);
    FIELD(transcript_style, headingGapLines);
    FIELD(transcript_style, leadGapLines);
    FIELD(transcript_style, listGap);
    FIELD(transcript_style, markdown);
    FIELD(transcript_style, conversationPanel);

    const TranscriptStyle::Compaction compaction{};
    FIELD(compaction, fill);
    FIELD(compaction, outline);
    FIELD(compaction, ink);
    FIELD(compaction, running);
    FIELD(compaction, done);
    FIELD(compaction, merging);
    FIELD(compaction, closedAll);

    const TabStyle tab_style{};
    FIELD(tab_style, fill);
    FIELD(tab_style, divider);
    FIELD(tab_style, selectedFill);
    FIELD(tab_style, selectedInk);
    FIELD(tab_style, ink);
    FIELD(tab_style, opacity);
    FIELD(tab_style, selectedOpacity);
    FIELD(tab_style, selectedRadius);
    FIELD(tab_style, weight);
    FIELD(tab_style, selectedWeight);
    FIELD(tab_style, height);
    FIELD(tab_style, tabHeight);
    FIELD(tab_style, gap);
    FIELD(tab_style, leading);
    FIELD(tab_style, reserveWidth);

    const ModalSpec modal{};
    FIELD(modal, ownCue);
    FIELD(modal, cancelCue);
    FIELD(modal, openCue);
    FIELD(modal, acceptCue);
    FIELD(modal, titleCentred);
    FIELD(modal, titleLarge);

    const AccountSurface surface{};
    FIELD(surface, showTabs);
    FIELD(surface, reorderTabs);
    FIELD(surface, promptCommand);
    FIELD(surface, draftCommandsOnly);
    FIELD(surface, focusPrompt);
    FIELD(surface, voiceMic);

    const AccountMenuStyle account_menu{};
    FIELD(account_menu, rowHeight);
    FIELD(account_menu, gap);
    FIELD(account_menu, paddingX);
    FIELD(account_menu, radius);
    FIELD(account_menu, maxWidthEm);
    FIELD(account_menu, tabMoveThreshold);
    FIELD(account_menu, dialogTextEm);
    FIELD(account_menu, fill);
    FIELD(account_menu, ink);
    FIELD(account_menu, hoverFill);
    FIELD(account_menu, markInk);
    FIELD(account_menu, hoverOpacity);
    FIELD(account_menu, join);
    FIELD(account_menu, joinRadius);
    FIELD(account_menu, mark);

    const Chirp tone{};
    FIELD(tone, startHz);
    FIELD(tone, endHz);
    FIELD(tone, durationMs);
    FIELD(tone, gain);
    FIELD(tone, synth);
    FIELD(tone, notes);
    FIELD(tone, attackMs);
    FIELD(tone, decayMs);
    FIELD(tone, sweepMs);
    FIELD(tone, gapMs);
    FIELD(tone, noise);

    const HelpLayoutStyle help_layout{};
    FIELD(help_layout, referenceWidth);
    FIELD(help_layout, referenceHeight);
    FIELD(help_layout, minScale);
    FIELD(help_layout, maxScale);
    FIELD(help_layout, titleSize);
    FIELD(help_layout, introSize);
    FIELD(help_layout, sectionSize);
    FIELD(help_layout, headingSize);
    FIELD(help_layout, keySize);
    FIELD(help_layout, textSize);
    FIELD(help_layout, titleWeight);
    FIELD(help_layout, sectionWeight);
    FIELD(help_layout, headingWeight);
    FIELD(help_layout, keyWeight);
    FIELD(help_layout, textWeight);
    FIELD(help_layout, lineHeight);
    FIELD(help_layout, rowGap);
    FIELD(help_layout, headingGap);
    FIELD(help_layout, groupGap);
    FIELD(help_layout, sectionGap);
    FIELD(help_layout, introGap);
    FIELD(help_layout, margin);
    FIELD(help_layout, columnGap);
    FIELD(help_layout, keyGap);
    FIELD(help_layout, maxColumns);
    FIELD(help_layout, pillPaddingX);
    FIELD(help_layout, pillPaddingY);
    FIELD(help_layout, pillRadius);
    FIELD(help_layout, pillGap);
    FIELD(help_layout, bannerMaxHeight);
    FIELD(help_layout, bannerMinHeight);
    FIELD(help_layout, bannerWordLeft);
    FIELD(help_layout, bannerWordRight);
    FIELD(help_layout, bannerKeep);
    FIELD(help_layout, bannerFadeLeft);
    FIELD(help_layout, bannerFadeRight);
    FIELD(help_layout, bannerFadeTop);
    FIELD(help_layout, bannerFadeBottom);
    FIELD(help_layout, bannerGap);

    const HelpSheet help_sheet{};
    FIELD(help_sheet, banner);
    FIELD(help_sheet, dim);

    const WindowApplication window;
    FIELD(window, autoAccountLabel);
    FIELD(window, centeredAccounts);
    FIELD(window, overlayOpacity);
    const JoinStyle join;
    FIELD(join, anchorRadius);
    FIELD(join, panelRadius);
    FIELD(join, joinRadius);
    FIELD(surface.copyChirp, startHz);
    FIELD(surface.copyChirp, endHz);
    FIELD(surface.copyChirp, durationMs);
    FIELD(surface.copyChirp, gain);
    FIELD(surface.clockNames, am);
    FIELD(surface.clockNames, pm);
#undef FIELD

    for (const auto& day : surface.clockNames.weekdays) out << "weekday " << std::quoted(day) << '\n';
    for (const auto& month : surface.clockNames.months) out << "month " << std::quoted(month) << '\n';
    for (const auto& app : surface.hideWhenAppsOpen) out << "hideWhenAppsOpen " << std::quoted(app) << '\n';
    for (const auto& prefix : transcript_style.hiddenToolPrefixes)
        out << "hiddenToolPrefixes " << std::quoted(prefix) << '\n';
    for (const auto kind : transcript_style.hideModeKinds) out << "hideModeKinds " << int(kind) << '\n';
    for (const auto& [x, y] : transcript_style.scannerCurve) out << "scannerCurve " << x << ' ' << y << '\n';
    out << "scannerMotion " << int(transcript_style.scannerMotion) << '\n';
    out << "caretMotion " << int(prompt_style.caretMotion) << '\n';

    const auto color = [&](const char* name, PrColor c) {
        out << "help_colors " << name << ' ' << c.r << ' ' << c.g << ' ' << c.b << ' ' << c.a << '\n';
    };
    color("background", help_sheet.colors.background);
    color("title", help_sheet.colors.title);
    color("intro", help_sheet.colors.intro);
    color("section", help_sheet.colors.section);
    color("heading", help_sheet.colors.heading);
    color("key", help_sheet.colors.key);
    color("keyFill", help_sheet.colors.keyFill);
    color("text", help_sheet.colors.text);
    color("rule", help_sheet.colors.rule);

#define CONSTANT(name) out << #name " " << style::name << '\n'
    CONSTANT(kBodySize);
    CONSTANT(kTabSize);
    CONSTANT(kTerminalSize);
    CONSTANT(kU);
    CONSTANT(kLinePitch);
    CONSTANT(kStripHeight);
    CONSTANT(kBubblePadX);
    CONSTANT(kBubblePadY);
    CONSTANT(kBubbleRadius);
    CONSTANT(kPromptHeight);
    CONSTANT(kPromptRadius);
    CONSTANT(kPromptPadX);
    CONSTANT(kPromptGap);
    CONSTANT(kPromptMaxLines);
    CONSTANT(kToolSize);
    CONSTANT(kToolPitch);
    CONSTANT(kToolGap);
    CONSTANT(kCursorHeight);
    CONSTANT(kCursorRadius);
    CONSTANT(kTextScaleStep);
    CONSTANT(kTextScaleMin);
    CONSTANT(kTextScaleMax);
    CONSTANT(kTextStepsDown);
    CONSTANT(kTextStepsUp);
    CONSTANT(kDefaultTextSteps);
    CONSTANT(kPromptPercent);
    CONSTANT(kOverlayOpacity);
    CONSTANT(kOverlayStripFill);
#undef CONSTANT
    return out.str();
}
} // namespace

int main(int argc, char** argv) {
    const std::string actual = dump();
    std::cout << actual;
    if (argc == 1) return 0;
    std::ifstream golden(argv[1]);
    if (!golden) {
        std::cerr << "Cannot read " << argv[1] << '\n';
        return 1;
    }
    std::istringstream current(actual);
    std::string before, after;
    bool same = true;
    for (int line = 1;; ++line) {
        const bool expected = bool(std::getline(golden, before));
        const bool found = bool(std::getline(current, after));
        if (!expected && !found) break;
        if (expected && found && before == after) continue;
        std::cerr << argv[1] << ':' << line << "\n- " << (expected ? before : "<end>")
                  << "\n+ " << (found ? after : "<end>") << '\n';
        same = false;
    }
    return same && golden.eof() ? 0 : 1;
}
