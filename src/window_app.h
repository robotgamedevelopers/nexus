// A Starlark window description compiled into native key captures and ordered panel draws.
#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "account_menu.h"
#include "chat_markdown.h"
#include "dashboard_style.h"
#include "model.h"
#include "policy/host.h"
#include "scanner_glow.h"
#include "style.h"
#include "ui_audio_cue.h"
#include "ui_settings.h"
#include "pr/app_input.h"

namespace nexus {

enum class WindowCommand { OutputSelection, Find, CopyMessage, ScrollTranscript, ClearComposer, ReplaceDraft, SelectPrompt, SelectTab, MoveTab, Zoom, OpenTerminal, ReopenTerminal, CloseTerminal, Stop, OpenTab, CloseTab, InvokeService, AccountCommand, AccountPicker, AccountAction, ResolveLimit, AccountMenu, HideMode, ReloadDashboard, Help, NewSession, StepSession, ArchiveSession, ArchivedSessions };
struct Shortcut {
    PrAppKey key;
    PrAppModifierFlags modifiers;
    WindowCommand command;
    int argument;
    std::string type{};
    // Whether a held key's repeats run it again (the window answer's repeating_keys: by default none, tab switching
    // included). Otherwise it runs once for each press, and its repeats run nothing.
    bool repeats = false;
    // Whether it still runs while the session menu is open, closing the menu (the window answer's session_menu_passes:
    // by default new_session, archive_session, help and select_tab). Otherwise the open menu takes its key and does
    // nothing.
    bool passesSessionMenu = false;
};
// Menu and Back are the phone's form (docs/voice.md): the list of AIs with its microphone, and the way back to it from
// a tab.
enum class Panel { Find, Board, Terminal, Spacer, Transcript, Prompt, Status, Account, LimitChoice, Native, TextArea, Label, ServiceReply,
                   Menu, Back };
// A row of the phone's list after its tabs (menu_rows): its title, and the window command it runs as a shortcut does.
struct MenuRow {
    std::string title;
    Shortcut command{};
};
// A modal the window draws (policy/rules/client/window.star _modals; Glenn, 2026-12-04: "All modals should be one
// thing, with configuration passed in from starlark"): all of it is the policy's, and src/view.cpp modalCard draws every
// one the same way. Its title and the lines under it ({name} fields the window fills from what opened it); its buttons,
// if any (the shipped modals have none: "enter/esc are implicit."), each with its words and its role: "yes" runs the
// modal's action as Enter does, "no" closes it as Escape does.
// A modal's one field (fields: at most one), under its title and lines: an address typed in (the server dialog), a
// secret typed or pasted in, masked (the secret dialog), or a stored secret shown masked, its value only while a press
// holds it (the vault's entry). Its kind is one of kModalFieldKinds; the placeholder shows in an empty field.
struct ModalField {
    std::string kind;
    std::string placeholder;
    bool operator==(const ModalField&) const = default;
};
struct ModalSpec {
    std::string title;
    std::vector<std::string> lines;
    std::optional<ModalField> field;
    std::string action;     // run on yes: one of kModalActions
    // The action plays its own cue (own_cue), and the modal's accept cue does not play: an action that closes a session
    // or a tab plays the close cue instead (Glenn, 2026-12-04: "iconic, for closing a session, and distinct from other
    // sounds"), so two cues never stack. False unless the declaration says so.
    bool ownCue = false;
    // cancel_cue: whether no (Escape, a press outside) plays the cancel cue. True unless the declaration says false.
    bool cancelCue = true;
    // open_cue: the modal shows with sounds.modal_open. False unless the declaration says so.
    bool openCue = false;
    // accept_cue: the sounds entry yes plays, one of kModalAcceptCues: "confirm" (sounds.confirm, the default) or
    // "select" (sounds.select, the generic selection sound; Glenn, 2026-12-05, of Enter on "Archive <session name>?": "it just
    // plays the same \"bloop\" as tab selection?"). Not played when own_cue says the action plays its own.
    std::string acceptCue = "confirm";
    // title_align: "center" (the default) or "left".
    bool titleCentred = true;
    // title_size: "large" (the default: the message card's display type) or "body" (the body type: a title that is a
    // sentence saying what to type, such as the server dialog's, which stays two lines on an iPhone).
    bool titleLarge = true;
    bool operator==(const ModalSpec&) const = default;
};
// The actions a modal's yes may run: archive the session the tab shows (Command-W), clear the session, sign the AI out (/logout). The
// window's own dialogs drawn by the same modal are named by theirs, and only the window opens them (openModalCard refuses
// them): the server dialog ("server": Enter keeps the address typed), the secret dialog ("secret": Enter gives the value)
// and the vault's pages ("vault").
inline constexpr const char* kModalActions[] = {"archive_session", "clear_session", "logout", "server", "secret", "vault"};
inline constexpr const char* kWindowModalActions[] = {"server", "secret", "vault"};
// The kinds of a modal's field (ModalField).
inline constexpr const char* kModalFieldKinds[] = {"address", "secret", "held"};
// The cues a modal's yes may play (accept_cue): the modals' accept cue, or the generic selection sound.
inline constexpr const char* kModalAcceptCues[] = {"confirm", "select"};
struct TabType {
    std::string title, group, native, service;
    bool operator==(const TabType&) const = default;
};

struct AccountItem {
    std::string text, action;
    bool selected = false;
};

struct TabStyle {
    unsigned fill = 0x1b1b1b, divider = 0x686868, selectedFill = 0x86c5ff, selectedInk = 0xffffff, ink = 0x999999;
    float opacity = 1, selectedOpacity = 0.5f, selectedRadius = 8;
    float weight = 400, selectedWeight = 700, height = style::kStripHeight;
    float tabHeight = 1.75f * style::kTabSize, gap = 8, leading = 0.8f * style::kU;
    bool reserveWidth = true;
    bool operator==(const TabStyle&) const = default;
};


struct PromptStyle {
    MotionCurve caretCurve;
    Motion caretMotion = Motion::Ease;  // how the caret's brightness moves between caretCurve's keyframes (caret_motion)
    unsigned fill = 0x303030, border = 0x3a3a3a, ink = 0xf3f3f3, selection = 0x3d5a80;
    float width = style::kPromptPercent, radius = style::kPromptRadius, paddingX = style::kPromptPadX;
    float height = style::kPromptHeight, gap = style::kPromptGap, maxLines = style::kPromptMaxLines;
    unsigned caretInk = 0xff801f;
    float textPeak = 1, caretPeak = 3, caretAspect = 0.618034f;
    float caretGap = 0, caretOffsetY = 0;
    float caretHeight = style::kCursorHeight, caretRadius = style::kCursorRadius, caretSeconds = 1.5f;
    float caretHold = 0.1f, caretFallRatio = 0.5f;
    PrVec2 segmentSize(float scale) const {
        const float h = caretHeight * scale;
        return {h * caretAspect, h};
    }
    bool bold = false;
    bool operator==(const PromptStyle&) const = default;
};

bool uiChord(std::string_view name, PrAppKey& key, PrAppModifierFlags& modifiers);
PrAppHotkey overlayBinding(policy::Host& host, std::string& why);

// The client lock's idle timeout in seconds (client_lock.h), from the client policy's `lock` event: {"idle_minutes": N},
// the shipped rule's from config `lock_idle_minutes`, 10 unless set. N is a whole number of minutes from 1 to 240; the
// lock cannot be turned off. Anything else is the default, with `why` saying what was wrong.
inline constexpr double kLockIdleMinutesDefault = 10;
inline constexpr double kLockIdleMinutesMost = 240;
double lockIdleSeconds(policy::Host& host, std::string& why);
// The same from the rule's answer (JSON), for the tests.
double lockIdleSecondsFrom(const std::string& answer, std::string& why);
// The account surface (its sounds, tab style, menu, ...) from a window answer or the config (JSON), as the window reads
// it; false when it is not valid. For the tests.
struct AccountSurface;
bool readSurfaceFrom(const std::string& answer, AccountSurface& surface);

struct AccountSurface {
    UiMetrics ui;
    UiColors colors;
    UiText words;
    UiKeys keys;
    UiFlags flags;
    UiFonts fonts;
    UiScroll scroll;
    std::map<std::string, DashboardStyle> dashboards;
    const DashboardStyle& dashboardStyle(const std::string& id) const {
        static const DashboardStyle plain;
        const auto it = dashboards.find(id);
        return it == dashboards.end() ? plain : it->second;
    }
    std::string clockText;
    UiClockNames clockNames;    // the profile's clock names (clock: weekdays, months, am, pm), for dates the window words
    Chirp copyChirp{1600, 480, 32, 0.04f};
    // selectChirp (sounds.select): the generic selection sound, the "bloop" (Glenn, 2026-12-05: "it just plays the same
    // \"bloop\" as tab selection? This is our generic \"selection\" sound see."). A tab selected plays it: sounds.tab
    // names it ("tab": "select"), and a modal whose accept_cue is "select" plays it on yes.
    Chirp selectChirp;
    Chirp tabChirp, confirmChirp, openChirp, closeChirp, sessionCloseChirp, menuOpenChirp, menuCloseChirp, sessionMenuOpenChirp, modalOpenChirp, dialogChirp, cancelChirp, readyChirp, holdChirp, discardChirp, sendChirp, stepChirp, startupChirp;
    Chirp nudgeChirp;   // an empty Enter that interrupts a working AI to read its queue (frame_host.cpp takeQueue)
    // sessionCloseChirp (sounds.session_close): a tab or an AI session closed, Command-W on a closable tab, an AI session
    // archived; played by View::chirpClosed alone, never `close`, which is the overlay hiding.
    // Command-N made a new session (sounds.session_new): played by View::chirpNewSession alone.
    Chirp sessionNewChirp;
    std::optional<std::vector<AccountItem>> items;
    std::vector<std::string> tabTitles;
    std::vector<std::string> quietAIs;      // notification_quiet_ais: AIs that post no notification (frame_host.h)
    // hide_when_apps_open: the bundle ids of launchers whose opening over the overlay hides it (platform.h
    // watchLaunchers). The shipped policy's list (policy/rules/config.json) until the policy answers.
    std::vector<std::string> hideWhenAppsOpen{"com.blacktree.Quicksilver"};
    TabStyle tabs;
    PromptStyle prompt;
    AccountMenuStyle accountMenu;   // the menu under an AI's tab (account_menu.h), from the policy's account_menu
    bool showTabs = true, reorderTabs = true, promptCommand = false, promptQuery = false;
    // draft_commands_only: the answer reads the draft (ui.draft) only when its first character is "/" or whitespace;
    // for any other draft it reads only that the draft is not empty. The window then asks again for a keystroke that
    // changes such a draft only when the draft starts or stops being one (WindowApplication::update), so typing plain
    // text never waits on the rules (Glenn, 2026-12-02: "every effect and sound should be triggered *immediately*").
    bool draftCommandsOnly = false;
    // The prompt takes the focus on every frame (the desktop and the iPad). Off on the phone, where the focus brings up the
    // on-screen keyboard over the microphone: a tap on the prompt focuses it there.
    bool focusPrompt = true;
    // The phone's microphones (docs/voice.md): the list's, and the prompt's dictation. Off unless the policy turns them on.
    bool voiceMic = false;
    // The phone's voice (docs/voice.md): more spoken forms of AIs' names, by AI (voice_names). How replies come back is
    // no setting: spoken on the menu, text in a tab (voice::replyOn).
    std::map<std::string, std::vector<std::string>> voiceNames;
    // The phone's list: the tabs it shows, by index, in its order (the dashboard, the AIs, then terminals); unset, all
    // of them in the strip's order.
    std::optional<std::vector<std::size_t>> menuTabs;
    std::vector<MenuRow> menuRows;
    std::map<std::string, ModalSpec> modals;    // by id, from the answer's modals (ModalSpec)
    // terminal_undo_close_seconds: how long the shell of a terminal tab Command-W closed is kept, to come back with
    // Command-Shift-T (terminal_undo.h; Glenn, 2026-12-05: "Let's learn what we can from rex and incorporate its good
    // ideas"). 0, and an answer that names none: ended at once, as before. 600 in the shipped policy.
    double terminalUndoCloseSeconds = 0;
    // terminal_undo_close_kept: how many of those shells are kept at once; a close past it ends the oldest. 0, and an
    // answer that names none: none kept. 16 in the shipped policy.
    std::size_t terminalUndoCloseKept = 0;
};

struct MessageCardStyle {
    unsigned fill = 0xffffff;
    unsigned ink = 0;
    unsigned emailInk = 0x477fba;
    float textSize = 34;
    float radius = 20;
    float backdropOpacity = 0.5f;
    float sideExtension = 0, verticalExtension = 10, selectorWidthEm = 16, askWidthEm = 40;
    float rowHeight = 1.45f, rowGap = 0.15f, headingGap = 0.8f;
    // The most choice rows a selector shows at once (visible_rows): past it, the rows scroll, the highlighted one always
    // in sight (View::selectorTop).
    float visibleRows = 10;
    float emailWeight = 700, unselectedWeight = 400, selectedRadius = 8, selectedOpacity = 0.5f;
    unsigned selectedFill = 0x86c5ff, selectedInk = 0xffffff;
    bool operator==(const MessageCardStyle&) const = default;
};

struct TranscriptStyle {
    unsigned fill = 0x252525;
    unsigned ink = 0xf3f3f3;
    unsigned personInk = ink;
    unsigned busInk = 0x86c5ff;
    std::map<std::string, unsigned, std::less<>> messageInks;
    std::optional<unsigned> panelFill, linkInk, readPathInk, commandInk, codeInk;
    unsigned codeFill = 0x303030;
    float codePadding = 6, codeRadius = 7, codeSizeOffset = 2;
    bool codeBackground = true;
    unsigned switchEmailInk = 0x86c5ff;
    unsigned noticeInk = 0xffffff;
    unsigned statusInk = 0xd8d8d8;
    float radius = style::kBubbleRadius;
    float pendingOutlineWidth = 3, sentOutlineWidth = 0, pendingDashSeconds = 2;
    float pendingTextPulse = 0.10f, pendingTextSeconds = 2.8f;
    // The outline of every card that takes all input, the whole window's or its tab's (View modalOutline): this wide
    // (modal_outline_width points before text scaling; 0 draws none), in the prompt caret's colour and pulse.
    float modalOutlineWidth = 3;
    float modalPulseSlowdown = 5;   // the modal outline breathes this many times slower than the caret
    // The Disconnected card's outline (and a refusal's in its place) held lit, never breathing: the card "never blinks
    // while the loss lasts" (AGENTS.md; disconnected_outline_still).
    bool disconnectedOutlineStill = true;
    bool idleAnimations = true;
    float batteryAnimationIdleSeconds = 0;
    // The active goal over the output area (Builder::goalOverlay): only its text, bold, in goal_ink, inside an outline in
    // the prompt caret's lamp, padded by goal_padding, on goal_fill (the panel's fill when unset), at most
    // goal_max_width_fraction of the area's width and goal_max_height_fraction of its height.
    float goalOutlineWidth = 4, goalPadding = 8, goalMaxWidthFraction = 1.f / 3, goalMaxHeightFraction = 1.f / 3;
    unsigned goalInk = 0xffffff;
    std::optional<unsigned> goalFill;
    float captionPaddingX = style::kBubblePadX / 2, captionPaddingY = style::kToolGap, toolGap = style::kToolGap;
    bool toolChevron = false;
    float toolChevronSize = 16, toolChevronGap = 8;
    unsigned toolChevronInk = 0xd8d8d8;
    float workLines = 3;                // a work group shows its latest this many lines (work_lines)
    unsigned sentOutlineInk = 0xffffff;
    bool showNotices = true;
    std::vector<std::string> hiddenNoticeFragments;
    bool showsNotice(const Entry& notice) const {
        // A marked command answer can quote text the profile normally suppresses.
        // Both the general notice policy and hide mode must keep it.
        if (notice.answer || notice.compaction) return true;
        if (!showNotices) return false;
        for (const auto& fragment : hiddenNoticeFragments)
            if (notice.text.find(fragment) != std::string::npos) return false;
        return true;
    }
    // Hide mode's classification (transcript_style.hide_mode; docs/policy.md "Hide mode"; Glenn, 2026-11-30: "OK so hide
    // mode does not apply to informational responses", "It's meant to hide AI to AI talk and chatter" and "and AI
    // command line stuffs"): the kinds it hides (stock: tool, the AI's commands, their output and every tool call,
    // sub-agent traffic among them; bus, messages between AIs) and the notices it hides as chatter, by fragment (stock:
    // none). Everything aimed at the person shows: the AI's prose, the person's messages, every other notice (answers,
    // refusals, errors, sign-in, credits, account switches), and always an answer the server marked.
    std::vector<EntryKind> hideModeKinds{EntryKind::Tool, EntryKind::Bus};
    std::vector<std::string> hideModeNoticeFragments;
    // Peer talk in hide mode (transcript_style.hide_mode.peer_talk; docs/peer-talk.md): "show", stock, draws peer
    // talk by hide_mode.kinds (the AI's prose shows, incoming bus messages and tool lines hide); "fold" shows nothing
    // of it (no line, no count, no space) but the AI's question that ends a peer turn.
    bool hideModeFoldsPeerTalk = false;
    bool hideModeHides(EntryKind kind, std::string_view text, bool answer) const {
        if (answer || kind == EntryKind::AI || kind == EntryKind::Person) return false;
        for (const EntryKind k : hideModeKinds)
            if (k == kind) return true;
        if (kind == EntryKind::Notice)
            for (const auto& fragment : hideModeNoticeFragments)
                if (text.find(fragment) != text.npos) return true;
        return false;
    }
    bool showTools = true;
    // Tool lines the transcript always leaves out, by the start of their text (hidden_tool_prefixes): sub-agent and bus
    // traffic, which the person reads as the replies and bus messages it makes.
    std::vector<std::string> hiddenToolPrefixes{"Agent:", "SendMessage:", "mcp__nexus__nexus_bus_send:", "nexus_bus_send:"};
    bool hidesTool(std::string_view text) const {
        for (const auto& prefix : hiddenToolPrefixes)
            if (text.starts_with(prefix)) return true;
        return false;
    }
    std::map<std::string, std::string, std::less<>> toolPrompts, toolPreviews;
    std::map<std::string, unsigned, std::less<>> toolInks;
    bool personBold = false;
    // How a person's bubble draws a Markdown heading in its text (person_headings): "as_prompt" (stock), as the prompt
    // showed it, the text at the body's size and weight; "headings", as an AI's reply draws one.
    bool personHeadingsAsPrompt = true;
    float glyphPeak = 1, glyphSeconds = 0.4f, glyphStagger = 0.055f;
    float personFlashPeak = 1, personFlashSeconds = 0.45f;
    float replyWidth = 100.0f / 1.5f;
    float replyMeasure = 160.f; // characters; AI reply paragraphs and bullets share this line (reply_measure)
    std::optional<unsigned> scannerInk;
    float highlightEnergy = 2.5f, highlightSeconds = 4, flashSeconds = 0.22f;
    MotionCurve scannerCurve{{0, 0}, {0.5, 1}, {1, 0}};
    Motion scannerMotion = Motion::Ease;    // how the head moves between scannerCurve's keyframes (scanner_motion)
    float scannerPause = 0.1f, scannerEase = 1.f / 30, scannerFade = 0.17f;
    float scannerGap = 0.15f * style::kU;
    float scannerSeconds = 1.5f, scannerPeak = 3, scannerPulseFloor = 0.12f;
    // The nudge's flash, its fade to dark, and the dark before the sweep restarts (scanner_glow.h ScannerNudge). The dark
    // is the nudge sound's length: sounds.nudge duration_ms, 220 ms shipped.
    float scannerNudgePeak = 1, scannerNudgeSeconds = 0.3f, scannerNudgeDarkSeconds = 0.055f;
    float scannerCountHold = 0.25f;     // a change of the agents working shows once it has held this long (ScannerCount)
    // Markdown's spacing in line pitches (Glenn, 2026-12-03: "I dislike the big spaces between the headings and the
    // bulleted lists", "they don't feel \"connected\""): a heading sits this close to what follows it, well under the
    // paragraph's blank line above it; a paragraph leads into the list right after it at lead_gap_lines; list items
    // stand list_item_gap_lines apart.
    float listItemGapLines = 0.25f;
    float headingGapLines = 0.3f;
    float leadGapLines = 0.5f;
    float listGap = 0.4f; // em between a list marker and its text
    // The compaction bubble (transcript_style.compaction; docs/compaction.md; Glenn, 2026-12-01: "Can we have compacting
    // as a green bubble?", "bold white text" and "a new color -- not used yet."): its fill and its thin outline, as
    // 0xRRGGBB (the policy gives "oklch(L C H)" or "#rrggbb"), the ink of its one bold line (white, oklch(1 0 0)), and
    // its words while the harness compacts (`running`) and once it has (`done`). The defaults are the switch bubble's, the AI's light blue (Glenn, 2026-12-04: "it's \"the ai\""): fill #1479b0,
    // white on it 4.8:1 (WCAG AA); outline #5cb4ef.
    struct Compaction {
        unsigned fill = 0x1479b0;
        unsigned outline = 0x5cb4ef;
        unsigned ink = 0xffffff;
        std::string running = "Compacting…";
        std::string done = "Compacted";
        // The merged session's bubble (/merge, docs/merge.md: Glenn, 2026-12-08, "you show me a blue bubble 'Merging'"),
        // drawn for a compaction entry that names the sessions merged (sync::merge::isBubble), and kept as its marker.
        std::string merging = "Merging";
        // /close all's fresh session's bubble (docs/merge.md), kept as its marker.
        std::string closedAll = "Closed all";
        bool operator==(const Compaction&) const = default;
    };
    Compaction compaction;
    bool markdown = true;
    bool conversationPanel = true;
    bool operator==(const TranscriptStyle&) const = default;
};

// Pixel width of `chars` body-face characters. Those characters are about half the body size wide (view.cpp heightOf).
inline float replyMeasurePx(float chars, float bodySize, float scale) {
    const float n = chars < 1.f ? 1.f : chars;
    return n * 0.5f * bodySize * scale;
}

// The paragraphs a bubble of `speaker` draws for `parsed` when they differ from it: a person's with its headings as the
// prompt drew them (person_headings "as_prompt"; chatAsPrompt). nullopt: draw `parsed` as it is.
std::optional<ChatMarkdown> bubbleParagraphs(const TranscriptStyle& style, EntryKind speaker, const ChatMarkdown& parsed);

// A transcript_style object, as the window policy gives it (docs/policy.md): false, with the reason, when malformed.
bool readTranscriptStyleJson(const std::string& json, TranscriptStyle& style, std::string& why);

struct SignInAccount {
    std::string name, label, email, provider{}, aiName{};
    bool operator==(const SignInAccount&) const = default;
};

struct LimitOffer {
    uint64_t session = 0, request = 0;
    std::string owner{}, account{}, model{};
    bool waiting = false, connected = false;
    bool operator==(const LimitOffer&) const = default;
};

// The packaged client rules (policy::Host("client") with no applied bundle), the window application's fallback when the
// person's applied policy fails: made and compiled once per process, on a thread of their own, never on a frame.
// prepareStockClient starts that (once; WindowApplication::update calls it too); stockClient gives the host once made,
// and null while it is still being made, never waiting. Called from the frame thread alone.
void prepareStockClient();
policy::Host* stockClient();

// Why the window refuses the client policy in host (its app.window answer for an AI's tab with the prompt open, a
// dashboard and a terminal, read by the window's own validator), or empty when it takes it.
std::string windowPolicyProblem(policy::Host& host);

class WindowApplication {
public:
    // The desktop's policy timer and startup read this before using settings outside a frame.
    uint64_t refreshPolicy(policy::Host& host, const std::function<void(uint64_t)>& describe);
    void update(policy::Host& host, const char* tab, const std::string& type, bool promptOpen, bool hasStatus,
                std::size_t activeTab, std::size_t tabCount, const std::string& group = {}, SignInAccount account = {},
                bool pickerOpen = false, LimitOffer offer = {}, const std::string& ui = "{}",
                const char* platform = nullptr,    // the keyboard's platform; null: this build's (style.h)
                // The active prompt's draft, put into ui as ui.draft. Given here and not in ui, a draft the last answer
                // said it does not read (draftCommandsOnly) changes nothing the window asks the rules for: typing a
                // plain character re-runs no Starlark. Absent: ui is used as given.
                const std::string* draft = nullptr, std::optional<uint64_t> ready = {});
    std::vector<Shortcut> shortcuts;
    std::vector<Panel> panels;
    std::map<std::string, TabType> types;
    std::vector<TabGroup> groups;
    std::optional<bool> closable;
    uint64_t layoutGeneration = 0;
    std::string label;
    std::string autoAccountLabel = "auto";
    bool centeredAccounts = false;
    bool signInOnSelect = false;
    AccountSurface surface;
    SignInAccount signInAccount;
    LimitOffer limitOffer;
    std::string limitAccountLabel, limitModelLabel;
    MessageCardStyle messageCard;
    TranscriptStyle transcriptStyle;
    float overlayOpacity = style::kOverlayOpacity;
    // Why the last client policy edit was refused (its answer invalid; the last good policy stays in use), until an
    // edit is adopted. Said in the client log, never in the transcript: the window still renders.
    std::string refused;
    // The validator's reason alone, and how many edits have been refused: never drawn in the window (Glenn, 2026-12-05:
    // "please don't show me stuff like this"); the log and whoever applied it have it.
    std::string refusedWhy;
    uint64_t refusals = 0;

private:
    void acceptPolicy(policy::Host& host);
    bool refusePolicy(policy::Host& host, uint64_t generation, const std::string& why);
    std::optional<uint64_t> checkedGeneration_;   // one verdict per program, whether a frame or the timer checked it
    std::string lastContext_;   // the context as the cache sees it: a draft the rules do not read is only its class
    bool draftCommandsOnly_ = false;    // the last answer used said draft_commands_only
    uint64_t generation_ = 0;
    std::optional<uint64_t> appliedGeneration_;
};


// Reads a window answer's menu_rows (docs/policy.md, The iPhone's form) into `rows`: absent is none; a malformed list is
// refused, with why. readWindow uses it on every answer; a test reads one alone.
bool readMenuRows(std::string_view json, std::vector<MenuRow>& rows, std::string& why);
// Reads a window answer's modals into `modals`: absent is none; a modal with no title, an unknown action, more than 4
// buttons, a button with no words or an unknown role, or a field (none is drawn yet) is refused, with why.
bool readModals(std::string_view json, std::map<std::string, ModalSpec>& modals, std::string& why);

} // namespace nexus
