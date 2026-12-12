// The window, declared each round as a Prax layout tree over lib/ui and Studio Kit: the tab strip (kit tabs), the
// transcript and the prompt (a kit text area). Prax lays it out, paints it, routes input to it, edits the prompt's text
// and keeps the transcript at its newest entry. The view keeps only what Prax does not: each AI's transcript scroll
// while another tab shows. Under an AI's transcript come the open entry as it grows, then the state cursor on its
// own line (cursor.h), coloured from the server's state and breathing while a turn is open.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "pr/compress.h"
#include "pr/font_set.h"
#include "pr/image.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"
#include "pr/text_edit.h"
#include "pr/text_font.h"
#include "pr/kit.h"
#include "pr/kit_choice.h"
#include "pr/kit_collection.h"
#include "pr/kit_theme.h"
#include "pr/layout_tree.h"
#include "pr/ui.h"

#include "account_menu.h"
#include "session_menu.h"
#include "prompt_history.h"
#include "attachments.h"
#include "account_picker.h"
#include "chat_markdown.h"
#include "chat_selection.h"
#include "help_sheet.h"
#include "credits_bubble.h"
#include "reply_images.h"
#include "image_clip.h"
#include "image_copy.h"
#include "cursor.h"
#include "device_facts.h"
#include "finger_scroll.h"
#include "hitch.h"
#include "model.h"
#include "prompt_quotes.h"
#include "scanner_glow.h"
#include "sync/disconnected.h"
#include "sync/problem_lines.h"
#include "terminal_undo.h"
#include "transcript_find.h"
#include "window_app.h"
#include "window_clock.h"
#include "native_tabs.h"

namespace nexus {
namespace sync {
class Sessions;
}

// How the window's own records are drawn. Its address owns the window's records (pr/ui_records.h).
struct Look {
    UiMetrics ui;
    UiColors colors;
    UiText words;
    UiFonts fonts;
    UiFlags flags;
    bool overlay = false;           // the window background and tab strip are see-through (style::kOverlayOpacity)
    int textSteps = 0;              // the text scale it is drawn at, in steps from 1 (style::textScale)
    TabStyle tabs{};
    PromptStyle prompt{};
    MessageCardStyle messageCard{};
    TranscriptStyle transcriptStyle{};
    float overlayOpacity = style::kOverlayOpacity;
};

// The kit theme the window is drawn in: Studio's dark theme with the window's colours and type sizes (style.h) at the
// text scale `steps` steps from 1.
PrKitTheme windowTheme(PrFontSet* fonts, bool overlay, int steps = 0, float opacity = style::kOverlayOpacity,
                       const MessageCardStyle& card = {}, const TranscriptStyle& transcript = {}, const TabStyle& tabs = {},
                       const PromptStyle& prompt = {}, const UiMetrics& ui = {}, const UiColors& colors = {}, const UiFonts& families = {});

// The shells of the terminal tabs, by Tab::id. Our own seam (Prax's terminal cannot run without a process), so that the
// tab logic runs in tests without one; terminals.h is the one over Prax's terminal (pr/terminal.h).
struct Terminals {
    virtual ~Terminals() = default;
    virtual bool open(std::size_t id) = 0;      // starts a new tab's shell; false, having printed why, if it cannot
    virtual void close(std::size_t id) = 0;     // ends its shell and frees it
    // Declares the one that shows this round under `parent`, filling the room the parent's other children leave, and
    // gives it focus.
    virtual void startPending(PrVec2) {}
    virtual void show(std::size_t id, PrLayoutNode parent) = 0;
    virtual void update(std::size_t id) = 0;    // services one that does not show this round
    virtual bool ended(std::size_t id) = 0;     // its shell exited and all of its output was read
    // Empty, or the one plain line its tab shows in place of a shell that cannot run on this machine at all, saying
    // what is missing and what to do (on Windows: WSL2, terminal_launch.h). Such a tab stays until Command-W closes it.
    virtual std::string problem(std::size_t id) {
        (void)id;
        return {};
    }
    // Its tab's label, or empty: the title its shell set, or while ssh runs in it the machine it reaches (remote.h).
    virtual std::string title(std::size_t id) = 0;
    virtual void setFontFamily(const std::string&) {}
    virtual void setTextScale(float k) = 0;     // every terminal's font, at the text scale k
    // Whether a new terminal can be opened now (on iOS: the server runs them and is heard; remote_terminals.h).
    virtual bool available() const { return true; }
    // Terminals whose shells run on the server (remote_terminals.h): the state each frame's link brings
    // (`connected`: while the server is heard), and a key, text or paste typed while the terminal `id` shows (true:
    // taken, sent to its shell). The desktop's own terminals take neither.
    virtual void received(const sync::Sessions& state, bool connected, Model& model) {
        (void)state;
        (void)connected;
        (void)model;
    }
    virtual bool typed(std::size_t id, const PrAppEvent& e) {
        (void)id;
        (void)e;
        return false;
    }
    // Whether the terminal id's own close control was tapped since last asked (iOS, with no Command-W to hand): the
    // view then closes its tab as Command-W does. The desktop's terminals have none.
    virtual bool takeCloseAsked(std::size_t id) {
        (void)id;
        return false;
    }
    // Undo close (terminal_undo.h): whether the terminal id's shell can be kept running with no tab, to come back with
    // Command-Shift-T: it runs, and its tab shows it (not a shell still starting, one that failed, or a line in its
    // place). False: Command-W ends it at once, as before.
    virtual bool reopenable(std::size_t id) {
        (void)id;
        return false;
    }
    // The terminal `from`, kept with no tab, is the terminal of the tab `to` from now on, its shell, screen and
    // scrollback as they were; `from` names nothing after. False, and no change, if `from` names no terminal.
    virtual bool rekey(std::size_t from, std::size_t to) {
        (void)from;
        (void)to;
        return false;
    }
};

// The sprint tab's page: nova-sprint's served board. Our own seam, as Terminals is, so that the tab logic runs in tests
// without a page; board.h is the one over Prax's HTML view (pr/html_view.h).
struct Board {
    virtual ~Board() = default;
    // Declares the page under `parent`, `extent` px, if there is one to show, and returns true. Otherwise declares
    // nothing, writes to `problem` one line that says what is happening or what failed and what to do, and returns false.
    virtual bool show(PrLayoutNode parent, PrVec2 extent, std::string* problem) = 0;
    // True when the last show() gave no page because the page failed to load (as against a wait, or no board): the
    // window then says it in one short line (ui_text dashboard_failed), whatever `problem` holds; the board's own
    // detail goes to the log (Glenn, 2026-11-29: "that's a nasty error message there (long and farty)").
    virtual bool loadFailed() const { return false; }
    virtual void hidden() = 0;                  // the sprint tab does not show this round
    virtual void setScrollStyle(const UiScroll&) {}
    // A finger's pan scrolls the page as Safari's does on an iPad (scroll_glide.h pan): a touch screen's window, whose
    // Prax ui context asks for touch pans (prUiSetTouchPans), says so. Elsewhere a phased scroll is a trackpad's.
    virtual void setTouchPans(bool) {}
    virtual void setBackgroundUpdates(bool) {}
    virtual void setRetrySeconds(double) {}     // how long after a failed load it tries again (ui_style)
    virtual void setTextScale(float k) = 0;     // the page's zoom, at the text scale k
    // The sprint tab was chosen, by its Command key or a click on its tab, whether or not it showed already: a page
    // that has left the board goes back to it.
    virtual void home() = 0;
    // Command-R on a dashboard tab (the policy's reload_dashboard command): the page loads again from its server, as a
    // browser's reload does, so that a new build of the page and its scripts shows. What shows stays until the new
    // page has drawn.
    virtual void reload() {}
    virtual void prepare(PrVec2) { home(); }
    virtual void cancelPreparation() {}
    virtual bool prepared() { return true; }
    // While held (the "Disconnected" card over the tab, disconnectedHolds), show() draws the page it drew last and asks
    // for no frame: the page does not change under the card. Released, the latest page shows again.
    virtual void hold(bool) {}
};

// The request a secret dialog shows (docs/secrets.md): never a value.
enum class VaultPage { None, Waiting, Saving, Names, Read, Write, Message };

struct SecretAsk {
    std::uint64_t id = 0;       // the request's id: a new one opens the dialog afresh
    std::string account;
    std::string what;           // the file asked for, such as oauth-token
    std::string asker;          // who asks: an AI, or empty for nexus itself
    std::string why;            // the asker's one-line reason, shown as quoted text
    VaultPage page = VaultPage::None;
    std::vector<std::string> names{};
};

// The ask card's one line (view.cpp askCard): what is asked, in plain words. The sign-in code's ask carries its line
// (ui_text.sign_in_code_hint, "Paste the code here"); an AI's ask is the AI's name and its reason, or what it asks for.
std::string askLine(const SecretAsk& ask);
// What a paste or a typed value gives once the spaces, line breaks and quote marks around it are cut: a paste that
// leaves nothing gives nothing (askCard). The sign-in code is cut the same way before it is checked and sent
// (LinkSignIn::submitCode): a code copied with its quotes still signs in.
std::string_view askValue(std::string_view text);

// The secret dialog's side of the window, with a server (frame_host.h LinkSecrets over sync/secrets.h SecretPrompt).
// Our own seam, so that the dialog runs in the headless window tests without a link. The value lives behind it, never in
// the view.
struct Secrets {
    virtual ~Secrets() = default;
    virtual bool openVault(std::string_view, std::string_view) { return false; }
    virtual const SecretAsk* showing() = 0;         // the request the dialog shows, or null for none
    virtual std::string_view typed() = 0;           // the field's text, drawn masked, valid for the round
    virtual void type(std::string_view text) = 0;   // the field's text changed
    virtual void submit() = 0;                      // Enter: the value goes to the server, and the dialog closes
    virtual void cancel() = 0;                      // Escape, or the dialog closed: the request is cancelled
};

// The window's question for its server where nothing names one (server_choice.h): on iOS, at first launch and when
// the person asks to change it. Our own seam, so that the dialog draws in a state shot without a link.
struct ServerChoice {
    virtual ~ServerChoice() = default;
    virtual bool asking() = 0;                      // the dialog shows
    virtual std::string_view current() = 0;         // the server kept now, or empty for none
    virtual std::string_view typed() = 0;           // the field's text, valid for the round
    virtual std::string_view problem() = 0;         // why the last Enter was not taken, or empty
    virtual void type(std::string_view text) = 0;   // the field's text changed
    virtual void submit() = 0;                      // Enter: checked, then kept and used, or a problem
    virtual void change() = 0;                      // the person asks to change the server: the dialog opens
    virtual void cancel() = 0;                      // closed: with a server kept, the dialog closes; else it stays
};

// The kit's record of one tab strip's tabs (pr/kit_choice.h PrKitTabs), freed with the view.
struct KitTabsFree {
    void operator()(PrKitTabs* tabs) const { prKitTabsDestroy(tabs); }
};
using KitTabs = std::unique_ptr<PrKitTabs, KitTabsFree>;

// An AI's transcript as the view lays it out (view.cpp transcript). Only the items in sight, and a screen's height
// either side, are declared each round; spacers stand for the rest, so the scroll covers the whole transcript and a
// round costs the same with fifty entries or fifty thousand. An item is an entry, or a run of tool lines, which stand
// together. Each item's height is the one it took at its last layout, or until then an estimate from its text.
// A place in an AI entry's Markdown (parseChatMarkdown): a paragraph, and in it a byte of its drawn runs (prose, a code
// block) or a row (a table); 0 is the paragraph's start.
struct EntryCut {
    std::uint32_t paragraph = 0;
    std::uint32_t at = 0;
};

// The part of an entry one transcript item lays out. A long AI entry (past kPieceEntryBytes, as a reply the server cut
// into 32 KB entries makes) is laid out by its pieces of about kPieceBytes each, so that the frame that brings it into
// sight sets the pieces in sight and not the whole entry (docs/frame-budget.md, "Long entries"): its paragraphs from
// `from` up to `to` (to.at 0: up to the start of to.paragraph; a paragraph past the last: to the end). An entry laid out
// whole is one piece, of every paragraph.
struct EntryPiece {
    EntryCut from;
    EntryCut to{~std::uint32_t(0), 0};
    std::uint32_t index = 0;    // its place among its entry's pieces
    std::uint32_t count = 1;    // its entry's pieces
};
inline constexpr std::uint32_t kPieceEntryBytes = 6 * 1024;
inline constexpr std::uint32_t kPieceBytes = 2 * 1024;

// TranscriptItems::continues: how an item stands below the one above it.
enum : std::uint8_t {
    kItemAfterEntry = 0,    // an entry's gap (the column's)
    kItemContinuesReply,    // AI text after AI text with nothing shown between: a paragraph's gap
    kItemAfterParagraph,    // the next piece of an entry, after a paragraph: a paragraph's gap
    kItemAfterListItem,     // the next piece of an entry, after an item of the same list: the list's gap
    kItemFlush,             // the next piece of an entry, inside a paragraph (lines, rows): no gap
};

struct TranscriptItems {
    std::uint64_t generation = 0;
    std::size_t entries = 0;                    // the transcript's entries grouped into items so far
    std::vector<std::uint32_t> first;           // each item's first entry
    std::vector<std::uint32_t> lines;           // its lines (line feeds and one, summed over a run of tool lines)
    std::vector<std::uint32_t> chars;           // its bytes of text
    std::vector<std::uint32_t> count;           // its entries (more than one for a run of tool lines, and for an AI
                                                // text with the texts that go on its block, Entry::continues, and the
                                                // entries hidden between them)
    std::vector<float> height;                  // px with the gap after it, as last laid out; 0 until it is
    std::vector<std::pair<std::uint32_t, PrLayoutNode>> declared;  // the items the last round declared, and nodes
    PrLayoutNode column = kPrLayoutNodeNone;    // the transcript's column, as the last round built it
    float width = 0;                            // the column's width at the last layout, px
    int steps = 0;                              // the text scale the heights were laid out at
    std::vector<std::uint8_t> continues;        // how each item stands below the one above it (kItemAfterEntry...):
                                                // hide mode's AI text after AI text, with only hidden entries between,
                                                // stands a paragraph's gap below it rather than an entry's, and the
                                                // pieces of a long entry stand as its paragraphs, lines and rows do
    std::vector<EntryPiece> pieces;             // the part of its entry each item lays out
    float inset = 0;                            // the column's inset above the first item at the last layout, px
    // The items the previous frame declared (View::frameSerial), in order: the overscan keeps them at no cost, and
    // takes on at most kOverscanBytes of others a frame (view.cpp declareItems).
    std::vector<std::uint32_t> held;
    std::uint64_t builtFrame = 0;               // the View::frameSerial of the frame that last declared items here
};

// The text of items newly declared beyond the view a frame may take on, bytes (view.cpp declareItems). The items in
// sight are always declared; the screen of overscan beyond them fills over the next frames when it is new, so that a
// window shown, a tab switched to or a jump sets one screen of new text in a frame, not two or three.
inline constexpr std::uint32_t kOverscanBytes = 4096;

// The bytes of entries whose searchable units the find bar makes in a frame (TranscriptFind::refresh): about 1.5 ms of
// Markdown on amd-1. A transcript of 5,000 entries is made in about 40 frames, the newest first.
inline constexpr std::size_t kFindUnitBytes = 48 * 1024;

// Hide mode (docs/policy.md, "Hide mode"): whether an entry stays in an AI's transcript. With the mode on, it hides only
// what `style` classes as AI-to-AI talk, chatter and the AI's command-line activity (TranscriptStyle::hideModeHides,
// transcript_style.hide_mode: stock, tool lines and bus messages); everything aimed at the person stays (Glenn,
// 2026-11-30: "OK so hide mode does not apply to informational responses", "It's meant to hide AI to AI talk and
// chatter", "and AI command line stuffs"). Off, every entry stays. Pure.
// A compaction of the AI's context stays in hide mode too: it is aimed at the person (docs/compaction.md).
inline bool hideModeKeeps(const TranscriptStyle& style, const Entry& e, bool hide) {
    return !hide || e.compaction || !style.hideModeHides(e.kind, e.text, e.answer);
}

// Where a transcript's view stood when hide mode changed, to stand there again in the other mode: the entry of the item
// at the top of the view and how far into it the view's top was, px.
struct HideAnchor {
    std::size_t entry = 0;
    float into = 0;
};

// The menu of the selected AI's live sessions, under its tab (session_menu.h, docs/accounts.md "Sessions"): one click on
// the tab when it is already selected opens it. Its gesture is fed the pointer and the keys by routeSessionMenu before
// the tab strip and the prompt see them; the menu draws below the tab's highlight.
struct SessionMenuRow {
    std::uint64_t id = 0;
    std::string label;
    CursorState state = CursorState::Idle;     // the row's light: grey stopped, blue at work, red down
    bool shown = false;                         // the session the tab shows: marked
};

struct SessionMenuView {
    SessionMenuGesture gesture;
    std::size_t tab = ~std::size_t(0);          // the Tab::id the menu drops from, while it shows
    std::size_t homeTab = ~std::size_t(0);      // the Tab::id it first opened on: Escape goes back to it
    // The session lit when Command-W passed through the open menu (session_menu_passes): the archive asks about it, not
    // the session shown; read once by the binding, in the same round. 0: none.
    std::uint64_t archiveRow = 0;
    // A Command tab key found the menu open, or following (routeSessionMenu): its select_tab binding, in this round,
    // carries the menu to the tab it selects (followSessionMenu).
    bool followStep = false;
    std::vector<SessionMenuRow> rows;           // the rows it opened with, newest first
    SessionMenuLayout layout;                   // as the last round laid it out, for the pointer and the keys
    MenuBox anchor;                             // the highlight it drops from, as the press found it
    float textInset = -1;                       // the tab label's left from the highlight's left; -1: unknown
    PrLayoutNode node = kPrLayoutNodeNone;      // the menu, as the last round built it
    PrLayoutNode joined = kPrLayoutNodeNone;    // the one shape of the tab and the menu (view.cpp joinedPanel), or none
    std::vector<PrLayoutNode> rowNodes;         // its rows
    std::vector<PrLayoutNode> rowTexts;         // each row's text
};

// Command-L's list of an AI's archived sessions (view.cpp archivedDialog; AGENTS.md "Sessions"): a modal over the
// window, newest first, paged by the server (`nexus-server archived-page`): the first page is asked as it opens, and
// the next once the highlight or the wheel reaches the last row held. Up and Down move the highlight, Enter or a click
// loads the session (View::loadSession), Escape closes it with nothing sent.
struct ArchivedListView {
    struct Row {
        std::uint64_t id = 0;
        std::string label;              // sync/tab_sessions.h sessionLabel
        std::uint64_t archivedMs = 0;   // when it was archived (the server's wall clock); 0: not known
    };
    static constexpr std::size_t kShown = 8;   // rows shown at once; the wheel and the arrows move through the rest
    std::size_t tab = ~std::size_t(0);  // the Tab::id it was opened on; ~0 while it is closed
    std::string ai;                     // whose archived sessions
    std::vector<Row> rows;              // the pages so far, newest first
    std::size_t highlight = 0;
    std::size_t top = 0;                // the first row shown
    bool asking = false;                // a page is asked and not answered
    std::uint64_t askedBelow = 0;       // the bound of the page asked (0: the newest)
    bool end = false;                   // the server has no more
    std::string problem;                // why no page came
    bool shown = false;                 // the dialog showed last round
    std::vector<PrLayoutNode> rowNodes; // the rows shown, as the last round built them (rowNodes[i] is rows[top + i])
    bool open() const { return tab != ~std::size_t(0); }
    // Closed, all it held forgotten; `shown` stays for the next round to close Prax's dialog.
    void close() {
        const bool was = shown;
        *this = ArchivedListView{};
        shown = was;
    }
};

// The account menu that drops from the active AI's tab on a touch screen, and the signed-in accounts dialog, the /account
// card and the /logout dialog (account_menu.h, docs/accounts.md "Switching accounts"). The menu's gesture is fed the
// pointer by routeAccountMenu before the tab strip sees it; the menu draws below the tab's highlight and changes nothing about the tab. On a desktop
// the pointer's menu under the tab is the session menu (SessionMenuView) and a double-click opens no account menu.
struct AccountMenuView {
    enum class Dialog : std::uint8_t { None, Account, Select, Logout };
    AccountMenuGesture gesture;
    std::size_t tab = ~std::size_t(0);          // the Tab::id the menu drops from, while it is open
    std::vector<AccountMenuRow> rows;           // the rows it opened with
    AccountMenuLayout layout;                   // as the last round laid it out, for the finger's lift
    MenuBox anchor;                             // the highlight it drops from, as the press found it
    float textInset = -1;                       // the tab label's left from the highlight's left; -1: unknown
    PrLayoutNode node = kPrLayoutNodeNone;      // the menu, as the last round built it
    PrLayoutNode joined = kPrLayoutNodeNone;    // the one shape of the tab and the menu (view.cpp joinedPanel), or none
    std::vector<PrLayoutNode> rowNodes;         // its rows
    std::vector<PrLayoutNode> rowTexts;         // each row's text
    Dialog dialog = Dialog::None;               // the dialog that shows
    std::size_t loginHighlighted = 0;           // keyboard selection in the centered sign-in card
    bool slotPicker() const { return dialog == Dialog::Select; }
    bool dialogShown = false;                   // a dialog showed last round
    std::size_t dialogTab = ~std::size_t(0);    // the Tab::id it was opened on
    std::vector<AccountMenuRow> dialogRows;     // its rows
    std::string logoutAccount, logoutShown, logoutNext;   // /logout: the account, its email, where the AI goes
};

// Every kind of popup the window draws (View::popups, view.cpp popupShown), each in the window's middle; the popup test
// (tests/window/test_popups.cpp) walks each one. A new popup names its kind here; one that Escape backs out of names it
// in kModalKinds too (below), and every other is a popup with no cancel.
inline constexpr const char* kPopupKinds[] = {"disconnected", "refusal", "account_selector", "sign_in",
    "account_dialog", "account_modal", "secret", "server", "lock", "dashboard_failed", "connecting",
    "terminal_problem", "no_tabs", "help", "modal", "archived", "limit"};

// The pictures the window draws from an image's bytes: a pasted image's stamp, a sent image in the person's bubble,
// an image an AI's reply names. Each is loaded off the frame thread, once for its bytes: the texture source opened and,
// where the window has a texture cache, realized there too (decoded and put on the device), since a cache with no task
// pool, as the app's has none, realizes an image inside the ask that first draws it. The frame only reads the image's
// header for its size (checkImage) and draws the picture once it is loaded, a box of its size until then; a frame
// never decodes, scales or uploads an image (Glenn, 2026-12-02: "please these must both be in the background, and don't
// load the same image twice pls!").
//
// Once: the bytes a paste loaded are the bytes its send uploads and the bytes its bubble draws (one shared buffer from
// the attachment to View::sentPictures), and a load is keyed by that buffer, so the stamp, the sending bubble (by its
// marker) and the sent bubble (by its path in incoming/) share one picture: one open, one decode, one texture. The
// load holds the bytes, so no other image's bytes take the key while it lives; it ends with the last holder.
class PictureLoads {
public:
    struct Picture {
        std::shared_ptr<const std::string> bytes;
        bool done = false;                          // the load ended: `source`, or `error` why not
        const PrTextureSource* source = nullptr;
        std::string error;
        std::uint64_t id = 0;
        Picture() = default;
        Picture(const Picture&) = delete;
        Picture& operator=(const Picture&) = delete;
        ~Picture() { prTextureSourceRelease(source); }
    };
    using Handle = std::shared_ptr<Picture>;

    // Runs a load off the frame thread. Unset: a thread of its own. A test sets one that keeps the jobs.
    std::function<void(std::function<void()>)> runner;
    // Any thread: a load ended, so a frame soon (the app's wake).
    std::function<void()> wake;

    // The picture of `bytes`, its load started the first time they are wanted; `textures` is the cache the window draws
    // from (null: none, as in a test), which the load realizes the picture in.
    Handle want(const std::shared_ptr<const std::string>& bytes, PrTextureCache* textures);
    // The loads that ended taken in, on the frame thread. Never waits.
    void poll();
    // The picture of `bytes` if one is held already (a paste's, while its stamp shows), or null; starts nothing.
    Handle held(const std::shared_ptr<const std::string>& bytes) const;
    // Waits for the loads running (the window's end: the cache they realize in is about to go).
    void finish();
    std::uint64_t started() const { return started_; }     // loads started: one per picture
    PictureLoads();
    ~PictureLoads();

private:
    struct Done {
        std::uint64_t id = 0;
        const PrTextureSource* source = nullptr;
        std::string error;
    };
    struct Inbox;
    std::shared_ptr<Inbox> inbox_;
    std::map<const std::string*, std::weak_ptr<Picture>> held_;
    std::map<std::uint64_t, std::weak_ptr<Picture>> loading_;
    std::uint64_t started_ = 0;
};


// The help sheet (help_sheet.h) while it is open: a popup card in the window's middle over a layer darkening the whole
// window, the strip included (help.dim), fully modal.
// Opened by /help (no key opens it), closed by Escape alone; the draft stays as it was
// (but for a typed /help, which ran). While it is open no input reaches the prompt, the transcript, the dashboard or a
// terminal (FrameHost::event gives every input event to helpInput); it scrolls when it does not fit.
struct HelpOverlay {
    bool open = false;
    HelpSheet sheet;
    std::optional<float> scrollTo;          // a scroll asked for before the sheet had a layout (top when it opens)
    PrLayoutNode layer = kPrLayoutNodeNone; // the dimmed layer over the whole window, as the last round built it
    PrLayoutNode card = kPrLayoutNodeNone;  // the popup in its middle
    PrLayoutNode closeKey = kPrLayoutNodeNone; // the esc key in its corner: a touch screen's Escape (helpInput)
    bool fingerOnClose = false;             // a finger is down on the esc key: its lift is Escape
    float dimDrawn = 0;                     // the black's alpha the last round drew the layer with (help.dim)
    PrLayoutNode scroller = kPrLayoutNodeNone;
    PrLayoutNode content = kPrLayoutNodeNone;
    // The plan (help_sheet.h planHelp) for the last size, scale and sheet: made again only when one of them changes,
    // so that a frame with the sheet open measures nothing.
    HelpPlan plan;
    HelpMeasure measured;
    PrVec2 plannedExtent{};
    float plannedK = 0;
    bool plannedBanner = false;               // whether the banner had loaded when the plan was made
    std::uint64_t sheetGeneration = 0, plannedGeneration = ~std::uint64_t(0);
    std::map<std::pair<int, int>, std::unique_ptr<PrTextFont, decltype(&prTextFontRelease)>> fonts;   // by size, weight
    const PrFontSet* fontSet = nullptr;     // the set the fonts were made from
    // The banner (docs/nexus-banner.png, carried in the program: helpBannerSource), loaded once, off the frame thread
    // (PictureLoads), from the window's first frame. Once loaded it is drawn, too small to see, while the sheet is
    // closed, so that its texture stays on the device and the sheet never shows without it (Builder::helpBannerWarm).
    std::shared_ptr<PictureLoads::Picture> banner;
    PrLayoutNode bannerNode = kPrLayoutNodeNone;   // the banner as the last round drew it, in the sheet or warming
};


// The voice panel's side of the window (src/voice_window.h, docs/voice.md): what the microphone is doing, what it
// heard as it forms, the one line saying who the prompt went to or why nothing was sent, and the person's choice of
// how replies come back. Unset in View, the panel shows that this build has no voice.
struct VoicePanel {
    bool listening = false;     // the microphone is on (or its final transcript is still to come)
    bool asking = false;        // the OS is asking the person for the microphone and speech recognition
    bool speaking = false;      // a reply is being spoken
    std::string heard;          // the transcript as it forms
    std::string line;           // who the last prompt went to, or why nothing was heard, sent or allowed
    bool trouble = false;       // the line says what went wrong (the prompt's dictation shows only that)
    // On the menu: the AI the last prompt from the menu went to, its reply so far, and the way into its tab.
    std::string to;
    std::string toTitle;
    std::string replyText;
    std::function<void()> press;   // the microphone button
    std::function<void()> openTo;  // opens `to`'s tab
};

struct View;
// The prompt box's and the transcript column's width, as a percent of a window `windowWidth` points wide, on this
// form factor: the policy's prompt_style.width on a desktop and a phone; on a tablet (View::idiom "pad", any OS) the
// window's width less ui_style.tablet_edge (20 pt, iPadOS's layout margin) a side, so that the header's first tab, the
// transcript and the composer share one left and one right edge (owner, 2026-12-03: "it seems excessive on the ipad.
// wasting a lot of space on a smaller screen").
float promptWidthFor(const View& view, float windowWidth);
// The tablet's edge in points (ui_style.tablet_edge), or 0 off a tablet.
float tabletEdge(const View& view);

// The typed commands nexus acts on natively, before the client policy is asked (Builder::promptKey): the person's stop
// and restart are never refused, whatever rules the window runs (a bundle the server pushed included). The draft's words
// exactly, whitespace aside: "/stop", "/stop all", "/restart". Anything else ("/restart window", "/stop now") is None,
// left to the policy.
enum class NativeCommand { None, Stop, StopAll, RestartAI };
NativeCommand nativeCommand(std::string_view draft);

struct View {
    WindowCalendar calendar;
    // What this device is and what its system shows (device_facts.h): set by the build, and by a test to each value.
    DeviceFacts device = buildDeviceFacts();
    std::unique_ptr<PrTextFont, decltype(&prTextFontRelease)> connectingFont{nullptr, prTextFontRelease};
    std::unique_ptr<PrTextFont, decltype(&prTextFontRelease)> clockFont{nullptr, prTextFontRelease};
    std::function<void(const Chirp&)> playChirp;
    // Plays a cue through playChirp, and none while locked (lockScreen): no sound says what an AI did.
    void chirp(const Chirp& cue) const {
        if (!lockScreen && playChirp) playChirp(cue);
    }
    // A tab or an AI session closed: the one request of the close cue, `sounds.session_close` (Glenn, 2026-12-04: "we should
    // have a sound for cmd-w, same for on tabs when closed, and AI session when closed. iconic, for closing a session,
    // and distinct from other sounds."). Called once per close, on the press that closes it and before the work: the
    // close key's CloseTab (view.cpp) and an archive answered yes (FrameHost's archiveSession). A close that a dialog
    // accepted plays this in place of the dialog's accept cue, never both; a dialog backed out of plays `cancel` alone.
    void chirpClosed() const { chirp(windowApp.surface.sessionCloseChirp); }
    // Command-N made a new session: the one request of `sounds.session_new`, once, on the press, before the create goes
    // (FrameHost's newSession; Glenn, 2026-12-04: "cmd-n should have a sound too", "rising in tone", "chick-ah").
    void chirpNewSession() const { chirp(windowApp.surface.sessionNewChirp); }
    AccountMenuView accounts;
    SessionMenuView sessionMenu;
    // The prompt's history browse (prompt_history.h): Up and Down in an empty AI prompt (routePromptHistory).
    PromptHistory promptHistory;
    PromptCommands promptCommands;
    std::uint64_t promptSession(const Tab& tab) const {
        return tabSession ? tabSession(tab.id) : shownSession ? shownSession() : 0;
    }
    // What the menu shows, decided from the server's state (frame_host.cpp). Unset, there is no menu and the commands
    // say why.
    // The active AI's menu rows (its signed-in accounts and the sign-in row); none while it has no accounts, the link is
    // down, or a switch is on its way.
    std::function<std::optional<std::vector<AccountMenuRow>>()> accountMenuRows;
    // The /account card's rows: every account linked to the active AI, signed in or not, the current one marked.
    std::function<std::vector<AccountMenuRow>()> accountLoginRows;
    std::function<void(const std::string&)> switchAccount;          // the active AI's session goes to this account
    // Signs in to the account and leaves the session where it is (the sign-in card's own sign-in, FrameHost::startLogin).
    std::function<void(const std::string&)> loginAccount;
    // /account: the session goes to the account, signed in to first when it is signed out (FrameHost::startLogin).
    std::function<void(const std::string&)> selectAccount;
    // /logout: the active AI's current account, its email, and where the AI goes after (empty: the sign-in prompt).
    std::function<bool(std::string&, std::string&, std::string&)> logoutTarget;
    std::function<bool()> logout;                                   // signs out and moves the AI, as the dialog says
    // The node a press opens the menu from this round: the active AI's tab (its highlight), or on the iPhone the AI's
    // name at the top of its page. kPrLayoutNodeNone: none.
    PrLayoutNode menuAnchor = kPrLayoutNodeNone;
    PrLayoutNode menuAnchorText = kPrLayoutNodeNone;                // the anchor's label, for the rows' text to line up
    struct GlyphTrail {
        struct Range { size_t start, end; double birth; };
        size_t tab = SIZE_MAX, entry = SIZE_MAX;
        uint64_t generation = 0;
        size_t bytes = 0;
        std::vector<Range> ranges;
    };
    GlyphTrail replyTrail;
    struct SentFlash {
        std::size_t tab, first;
        uint64_t generation;
        std::string text;
        double since;
    };
    std::vector<SentFlash> sentFlashes;
    // What this window sent and the server's state does not hold yet: drawn as the person's sending bubble, and the AI
    // shown at work from the press (FrameHost::cursorShown). A hidden one is Command-N's opening prompt, which goes to
    // the AI only (Glenn, 2026-12-05: "'Let's begin' should only go to the AI, not on the screen"): never drawn, never
    // held again, but the AI still shows at work until the server takes it.
    // `session`: the session it was sent to, as the tab showed it (0 on Command-N's page until its session is made); it
    // shows only while its tab shows that session (Glenn, 2026-12-05: "... switch back and between, and the queues
    // remain there, inside each session.").
    struct OutgoingBubble {
        size_t tab;
        uint64_t action;
        std::string text;
        bool hidden = false;
        uint64_t session = 0;
        bool wakeOnSend = false;
    };
    // Whether a sending bubble shows on tab `tab` now: its tab's, of the session the tab shows (tabSession; unset: every
    // one of its tab's).
    bool showsOutgoing(const OutgoingBubble& b, std::size_t tab) const {
        return b.tab == tab && (!tabSession || b.session == tabSession(tab));
    }
    std::vector<OutgoingBubble> outgoing;
    std::map<std::pair<size_t, std::string>, std::string> attachmentLabels;
    bool dialogVisible = false, savingPower = false;
    double lastInput = -100;
    std::function<void(bool)> setQuiet;
    // /restart (client_restart.h): quits this window and starts it again; unset where that is not supported.
    std::function<void()> restartClient;
    std::function<void()> quit;  // /quit: ends this window only (the main loop stops); the server is not asked anything
    ChatMarkdownCache markdown;
    // The images AI replies name by path (reply_images.h): asked of the server by the host (frame_host.cpp), drawn here.
    ReplyImages images;
    std::uint64_t imageFrame = 0;               // the host counts its frames for images.trim
    // Writes a copy's every flavour (image_clip.h ClipContent) to the clipboard, true when it did: the platform's own
    // (main.cpp, main_ios.cpp, main_android.cpp). It plays nothing, as `copy` does. Unset: only the text is copied.
    std::function<bool(const ClipContent&)> copyClip;
    // The image menu (image_copy.h ImageMenuGesture): its one row, Copy Image, at the pointer of a right press on a
    // reply's image (routeImageMenu), drawn in the selector layer as the session menu is.
    struct ImageMenuView {
        ImageMenuGesture gesture;
        ClipImage image;                         // the image it copies
        PrLayoutNode box = kPrLayoutNodeNone;    // that image's frame, the one copy's flash draws over
        std::size_t tab = ~std::size_t(0);       // the Tab::id it opened on
        float x = 0, y = 0;                      // the press that opened it
        AccountMenuLayout layout;                // as the last round laid it out
        PrLayoutNode node = kPrLayoutNodeNone;
    } imageMenu;
    // A finger held still on a reply's image (touch screens): it copies at ui_style image_long_press_ms.
    ImageLongPress longPress;
    ClipImage longPressImage;
    PrLayoutNode longPressBox = kPrLayoutNodeNone;
    // The last copy of an image: the frame of the very image copied (its box in the layout, so another image of the
    // same path does not flash) and the frame time it was copied at, for its flash (ui_style image_copy_flash_*), drawn
    // over that image's frame alone.
    PrLayoutNode flashBox = kPrLayoutNodeNone;
    double flashStart = -1e9;
    // The session an AI tab shows, for its images; unset or 0: none yet, and the place says so.
    std::function<std::uint64_t(const Tab&)> sessionOf;
    // Every picture's load (PictureLoads), shared by the stamps, the sent bubbles and the replies' images.
    PictureLoads pictureLoads;
    // Each shown image's picture, wanted when first drawn and let go with its slot (dropImage).
    using Picture = PictureLoads::Handle;
    std::map<ImageRef, Picture> pictures;
    // The images this window sent as attachments, kept from the send (FrameHost::finishUpload) and drawn in the
    // person's message, under its line that names the image's path in incoming/: by tab id and that path. The window's
    // own copy, so nothing is asked of the server; the oldest go past kMaxSentPictures (their messages then show the
    // path alone, as before the window held them).
    struct SentPicture {
        std::shared_ptr<const std::string> bytes;
        ImageFacts facts;
        Picture picture;
        std::uint64_t order = 0;
    };
    static constexpr std::size_t kMaxSentPictures = 32;
    std::map<std::pair<std::size_t, std::string>, SentPicture> sentPictures;
    std::uint64_t sentPictureCount = 0;
    void keepSentPicture(std::size_t tab, std::string path, std::shared_ptr<const std::string> bytes);
    // The pending attachments' stamps (attachmentStrip): each ready one decided once to be an image or not, and an
    // image's texture, by the attachment's id; let go when the attachment is.
    struct TrayStamp { bool decided = false, image = false; ImageFacts facts; Picture picture; };
    std::map<std::uint64_t, TrayStamp> trayStamps;
    // The row of pending attachments above the prompt at the last build (attachmentStrip), or none.
    PrLayoutNode attachmentTray = kPrLayoutNodeNone;
    // A sending bubble ended: its pictures held by marker (one per line of its text) are let go; those held by the
    // sent path stay.
    void forgetSending(std::size_t tab, const std::string& text);
    void dropImage(const ImageRef& ref);
    ~View();
    struct TableFrame {
        std::vector<std::string> headings;
        std::vector<PrKitTableColumn> columns;
    };
    std::deque<TableFrame> tableFrames; // column descriptors stay alive for the entire Prax round

    // The prompt's Markdown placed in its text (chatSourceRuns), parsed again only when the text the prompt shows changes.
    std::string promptMarkdownText;
    std::vector<ChatSourceRun> promptRuns;
    std::vector<ChatInlineSpan> promptSpans;   // its spans of emphasis, strong and code (chatInlineSpans)
    std::size_t promptStyledTo = 0;     // the end of the last span the prompt draws in its faces (promptStyleRuns)
    bool promptParsed = false;
    std::uint64_t promptParses = 0;            // how many times it was parsed: once for each text it showed
    // The caret the person's last edit left, while it stays there: a span whose closing marker that edit typed renders
    // at once, though the caret stands on its edge.
    std::optional<std::uint32_t> promptSettled;
    // The draft as the prompt shows it, its quotes rendered and each one unit (prompt_quotes.h), made again only when
    // the draft changes (promptShownOf); the caret the prompt takes after an edit that changed more than the area did
    // (a quote removed whole), in what shows; and the selection the prompt had at the end of the last round, which a
    // move inside a quote is snapped from (snapPromptOffset).
    PromptShown promptShown;
    std::string promptShownDraft;
    std::optional<std::uint32_t> promptShownCaret;
    std::uint32_t promptAnchorBefore = 0, promptCaretBefore = 0;
    std::vector<PrLayoutNode> promptQuoteBars;  // the bars drawn beside the prompt's quotes this round, in draft order
    // Each tool line's links by the line's shown text, emptied past 512 lines, so a line is parsed once, not per round.
    std::unordered_map<std::string, std::vector<ChatLink>> toolLinks;
    // A sent bubble's balanced width (balancedSentMaxWidth) by its text, face and room, emptied past 512, so a bubble is
    // measured once, not per round: a round that draws it again only looks it up.
    std::unordered_map<std::string, float> balancedWidths;
    // An AI paragraph's orphan break (view.cpp orphanBreak) by its text, faces and width, emptied past 4,096 (a 32 KB
    // entry in sight holds hundreds of paragraphs, and two of them past 512 emptied it within each round): the shaping
    // runs once per paragraph and width, never per round.
    std::unordered_map<std::string, std::size_t> orphanBreaks;
    // A table's columns that wrap at spaces alone (view.cpp tableWholeWordColumns) by its cells' text and faces and its
    // room, emptied past 64: each word of every cell is measured once per table and width, never per round (a
    // 2,000-row table took 20 ms a round to measure, docs/frame-budget.md, the audit of 2026-12-02).
    std::unordered_map<std::string, std::vector<bool>> tableWholeWords;
    // A long table's columns as its pieces all size them (view.cpp tableSizing), by the same key, emptied past 64: each
    // piece of the table holds two rows of no height, of each column's widest cell and longest word, so that every piece
    // takes the columns the whole table would.
    struct TableSizing {
        std::vector<bool> whole;                // as tableWholeWords
        std::vector<std::uint32_t> widest;      // each column's widest cell, by its row
        struct Word { std::uint32_t row = 0; PrKitTextRole role{}; std::string text; };
        std::vector<Word> longest;              // each column's longest word, in its run's role
    };
    std::unordered_map<std::string, TableSizing> tableSizings;
    // Text layouts made to typeset bubbles (balance, orphans) since the view began; a round served from the caches adds
    // none (window_functional_sent_balance, window_functional_reply_orphans).
    std::size_t typesetLayouts = 0;
    std::unique_ptr<PrTextFont, decltype(&prTextFontRelease)> inlineFont{nullptr, prTextFontRelease};
    // Faces a run's look needs that no kit role has (a bold prompt, bold italic for emphasis in bold text), each
    // made once for its family and style (madeFace).
    struct MadeFace {
        const PrFontFamily* family;
        std::unique_ptr<PrTextFont, decltype(&prTextFontRelease)> font;
    };
    std::vector<MadeFace> madeFaces;
    // The prompt's text while it holds a quote or Markdown that sets a face (emphasis, strong, inline code): a buffer
    // of the view's own, so each is a style run of it (promptStyledBuffer); with neither the area edits the value, as
    // it always did.
    std::unique_ptr<PrTextEditBuffer, decltype(&prTextEditBufferDestroy)> promptBuffer{nullptr, prTextEditBufferDestroy};
    double promptBufferMade = -1;   // the frame time that made it
    std::size_t promptStyledTab = 0;    // the tab (Tab::id) whose prompt the last round styled
    std::uint64_t promptRestyles = 0;   // the key of the point read to run one more round (promptRestyleRound)
    ChatSelection selection;
    bool promptPointerDown = false;
    std::optional<uint32_t> marginAnchor;
    // Writes the text to the clipboard, true when it did. It plays nothing: the view sounds the copy once, on the
    // press (copyFrom), whichever path copied.
    std::function<bool(const std::string&)> copy;
    std::function<void(const std::string&)> openLink;
    // With a server: whether entries older than the window holds are still being fetched for an AI's tab (Tab::id).
    std::function<bool(std::size_t tab)> historyLoading;
    // The find bar (Command-F) over one AI tab's transcript (transcript_find.h). It belongs to the tab it was opened
    // on and closes when another tab shows.
    struct FindBar {
        bool open = false;
        bool focus = false;         // the field takes the focus, its text selected, at the next round
        bool reveal = false;        // the current match is scrolled into view at the next round
        std::size_t tab = ~std::size_t(0);
        TranscriptFind matches;
        PrLayoutNode field = kPrLayoutNodeNone;
    } find;
    // What in the transcript takes a press this round (a bus message's first line), and what the press
    // does: FrameHost gives a press over one to it, ahead of the selection.
    struct Control {
        PrLayoutNode node;
        std::function<void()> act;
    };
    std::vector<Control> controls;
    std::vector<PrLayoutNode> workNodes;    // the work groups (runs of tool lines) the last round declared
    Model* model = nullptr;
    Look* look = nullptr;
    Terminals* terminals = nullptr;             // the terminal tabs' shells; unset, Command-T adds none
    bool newTerminalButton = false;             // a + after the last tab opens a terminal (iOS: no Command-T to hand)
    Board* board = nullptr;                     // the sprint tab's page; unset, the tab says it has none
    PrVec2 extent{};                            // the window's extent in px, which the host sets before each frame
    PrRect headerNotch{};                       // host-measured display obstruction in logical view coordinates
    PrLayoutNode headerTabs = kPrLayoutNodeNone;
    float headerHeight = 0;
    uint64_t revealedHeaderTab = 0;
    float revealedHeaderWidth = 0;
    std::shared_ptr<policy::Host> application = std::make_shared<policy::Host>("client");
    WindowApplication windowApp;
    NativeTabs nativeTabs;
    std::map<std::string, KitTabs> groupStrips;
    struct TabWidth { std::string title; float advance = 0; };
    PrTextShaper* windowShaper = nullptr; // borrowed from the window for measuring tab titles
    std::vector<TabWidth> tabWidths;
    std::vector<PrLayoutNode> tabNodes;
    bool keyboardTabSelection = false; // suppress the stationary pointer highlight until it moves
    PrLayoutNode accountAnchor = kPrLayoutNodeNone;
    PrLayoutNode accountMenu = kPrLayoutNodeNone;
    std::vector<PrLayoutNode> accountRows;
    // The last /info card drawn (sessionInfo in view.cpp): its labels and its values, for the tests that measure it.
    std::vector<PrLayoutNode> sessionInfoLabels, sessionInfoValues;
    std::string lastHighlightedAccount;
    uint64_t tabGroupGeneration = 0;
    uint64_t draggingTab = 0;
    std::function<std::string(const std::string& service, const std::string& text)> requestService;
    std::string extensionProblem;
    int askedTextSteps = 0;                     // the text scale the keys asked for, applied at the next frame's start
    // The share of the policy's prompt width the prompt box and the transcript's column take, applied at the next
    // frame's start: the policy's on a desktop and a phone; on a tablet (idiom "pad") the window's width less
    // ui_style.tablet_edge a side (promptWidthFor).
    // The AI's replies and the person's messages take the column's whole width rather than the policy's reply_width and
    // person_bubble_max_percent (two thirds and a half), applied at the next frame's start: false on a desktop, true on
    // an iPad and an iPhone (main_ios.cpp, ui_flags.mobile_full_width_replies), where those shares wrap text short.
    bool fullWidthMessages = false;
    // The dialogs typed into (the server, a secret) stand at the window's top rather than its centre: true on iOS and
    // iPadOS (main_ios.cpp), where the on-screen keyboard covers the window's lower part and a modal is placed over
    // the whole window.
    bool dialogsAtTop = false;
    // A tap outside the prompt's box ends editing, and the on-screen keyboard goes down, as in other apps: true on iOS
    // and iPadOS (main_ios.cpp). A drag or a scroll is no tap, and a tap on a tab or in the prompt's box ends nothing
    // (FrameHost::watchTap). The draft stays.
    bool tapEndsEditing = false;
    bool promptDismissed = false;               // a tap ended editing: the prompt does not take the focus back until
                                                // a press in its box, a key, or another tab
    std::string notice;                         // shown in place of the transcript when there are no tabs
    std::function<void()> hide;                 // Escape: hides the overlay (overlay.h escape); unset when
                                                // windowed, where Escape does nothing
    std::function<void()> stopAll;              // /stop all: a stop of every live session of the tab's AI
    std::function<void()> stop;                 // Command-Escape on an AI's tab: stops the AI's work (with a
                                                // server, a stop action for the server to decide); unset, nothing
    std::function<void()> takeQueue;            // an empty Enter on an AI's tab while it works with prompts queued:
                                                // a take-queue action for the server to decide; unset, nothing
    std::function<void(const std::string&)> mergeSessions;  // /merge or /close all on an AI's tab: the text sent for
                                                // the server to merge (or close) every session of its AI, the tab
                                                // showing the new one once made (docs/merge.md)
    std::function<void()> restartAI;            // /restart on an AI's tab: "/restart" sent to the session it shows, for
                                                // the server to restart that AI's driver (sync/tab_sessions.h
                                                // restartAI); unset (no server), the line under the prompt says so
    std::function<void()> newSession;           // Command-N on an AI's tab: a create of a session with its AI, which
                                                // the tab shows once the server makes it (sync/tab_sessions.h); unset,
                                                // none
    // The live sessions of the AI whose tab is in front, newest first (sync/tab_sessions.h sessionRows): the session
    // menu's rows (routeSessionMenu). Unset: no menu.
    std::function<std::vector<SessionMenuRow>()> sessionList;
    std::function<void(std::uint64_t)> showSession;  // a row picked: the tab in front shows that session
                                                     // (sync/mirror.h Mirror::show); unset, nothing
    // The modal that shows (openModalCard; view.cpp modalCard draws every one from its policy declaration, window_app.h
    // ModalSpec), or none: its id, the tab it was opened on (it goes when that tab is not in front), what its action
    // acts on (archive_session: the session's id), and the {name} fields its lines are filled with. Its yes (Enter or
    // the yes button) runs the declaration's action (answerModal); its no (Escape or the no button) forgets it.
    struct ModalAsk {
        std::string id;
        std::size_t tab = 0;
        std::uint64_t subject = 0;
        std::map<std::string, std::string> fields;
    };
    std::optional<ModalAsk> modal;
    bool modalShown = false;
    // The clear_session modal answered yes on the tab of this id (answerModal): the next round runs /clear there, as
    // typed (view.cpp closeShownSession), and forgets it.
    std::optional<std::size_t> clearAsked;
    // shownSession names the session the tab in front shows (0 for none, or the primary's), for Command-W's modal.
    std::function<std::uint64_t()> shownSession;
    // The session archived (Command-W answered yes, or a clean one at once); `closeCue`: it plays the close cue
    // (View::chirpClosed), false when the question's yes played its own accept cue (accept_cue) in its place.
    std::function<void(std::uint64_t, bool closeCue)> archiveSession;
    // Command-L on an AI's tab: its archived sessions (ArchivedListView). askArchived asks the server for the page of
    // the AI's below an id (0: the newest; LinkPort::requestArchived); loadSession sends the load of one and has the
    // tab show it once the server holds it again (sync::ActionKind::Load, Mirror::awaitLoadShown).
    ArchivedListView archived;
    std::function<void(const std::string&, std::uint64_t)> askArchived;
    std::function<void(std::uint64_t)> loadSession;
    // Whether session `id` of the tab in front holds nothing yet, as far as the state tells (sync::archivesWithoutAsking:
    // the server holds it clean, or every entry from its transcript's start is a notice and nothing is queued). False
    // when it cannot tell (not in the state); unset, always false. For Command-W's no-question archive.
    std::function<bool(std::uint64_t)> sessionLooksClean;
    // Command-W on a new session's page the server has not made yet: closed at once (FrameHost); false for none.
    std::function<bool()> closeNewSession;
    std::function<void()> closeSession;         // /close confirmed on an AI's tab: a close of the session it shows,
                                                // for the server to decide (sync/client.h closeActions); unset, none
    // With a server: the AI's text still growing in the session an AI's tab (by Tab::id) shows, the open entry
    // (sync/mirror.h Mirror::open), shown after the transcript as it grows; null or empty for none. Unset: none.
    // Chords the platform takes ahead of the view's keys and hands over for the next round, as if pressed then
    // (key_forward.h: macOS never gives the view a keyDown for Command-Escape). Matched against the shortcuts like a
    // captured key, under the same modal rules, and cleared each round.
    std::vector<std::pair<PrAppKey, PrAppModifierFlags>> forwardedChords;
    // The key bindings run so far (captureShortcuts, and a touched key's row), one for each press of a bound chord or tap
    // of its row: a held key's repeats add none.
    std::uint64_t bindingsRun = 0;
    // The shortcuts a touch control outside the round chose (a key's row of the account menu, routeAccountMenu;
    // touch_keys.h), run by the next round as its key's binding is, through the same path, then cleared.
    std::vector<Shortcut> touchShortcuts;
    std::function<const std::string*(std::size_t id)> growing;
    // Whether that growing text goes on the AI's text block of the AI entry before it (sync::SessionEntry::continues):
    // then the transcript draws it as one text with that entry's item (TranscriptItems). Unset: it does not.
    std::function<bool(std::size_t id)> growingContinues;
    // Whether the AI's text still growing in a tab is peer talk (sync::SessionEntry::peer): in hide mode it shows
    // nothing, never drawn and then taken away (docs/peer-talk.md).
    std::function<bool(std::size_t id)> growingPeer;
    // With a server: the state cursor of an AI's tab (by Tab::id), under its last text (cursor.h). Unset: none.
    // It shows a send at once (FrameHost::cursorShown): a send pressed shows the AI at work until the server's state
    // holds it; nothing pressed shows idle ahead of the server (models/PressedLook.tla).
    std::function<CursorState(std::size_t id)> cursor;
    // The server's state cursor alone, as `cursor` is before any press shows (sync::cursorOf): what the keys read
    // (whether the AI works, for the prompt's keys: AGENTS.md "Prompts and sending", unchanged by what a press shows).
    // Unset: `cursor`.
    std::function<CursorState(std::size_t id)> serverCursor;
    // With a server: whether the AI of a tab (by Tab::id) is out of credits, on which account and when they reset
    // (CreditsShown); nullopt when it is not. The tab shows one "Out of credits" bubble while it is (credits_bubble.h).
    // Unset: never.
    std::function<std::optional<CreditsShown>(std::size_t id)> outOfCredits;
    // With a server: whether the harness of a tab's AI (by Tab::id) is compacting its context now. The tab shows one
    // "Compacting…" bubble while it is, in the place the "Compacted" one then stands (docs/compaction.md). Unset: never.
    std::function<bool(std::size_t id)> compacting;
    // The goal a tab (by Tab::id) shows: the server's, or one the person just set with `/goal <text>`, from the press
    // until the server takes it or refuses it (FrameHost::pressedGoals_; Glenn, 2026-12-02: "everything driven by the
    // user from input, must have immediate change").
    std::function<std::string(std::size_t id)> goal;
    std::function<void()> cancelGoal;
    // With a server: whether a send of `text` from the tab at this position would be refused here, before it reaches
    // the link (FrameHost::sendRefused: no session yet, an upload in flight, a sign-in the Enter opens instead, a
    // prompt over the limit, nothing to send). Asked before the send blip, so a send refused here makes no sound (the
    // refusal is local and instant: it is decided first). Unset: never refused.
    std::function<bool(std::size_t tab, const std::string& text)> sendRefused;
    std::function<unsigned(std::size_t)> activeAgents;
    // The notices whose technical detail shows (by Tab::id and transcript index): a click on a notice's
    // ui_text.show_details opens it, and on hide_details closes it. The window's own, visual only, like a scroll place.
    std::set<std::pair<std::size_t, std::size_t>> openDetails;
    std::string choiceKind, choiceValue;
    // The first choice row a selector shows (message_card.visible_rows at a time): moved only to keep the highlighted row
    // in sight (Glenn, 2026-12-05, of Command-L's list: "it should scroll and wrap around").
    std::size_t selectorTop = 0;
    std::size_t choiceTab = SIZE_MAX;
    // Each session's working scanner, kept whichever session or tab shows: the sweep is a function of the time since
    // that session's AI began working, so a session shown again has its light where it would be had it never been left
    // (Glenn, 2026-11-30: "it should be tracked as a function of time so I can return and it is not reset to left.";
    // 2026-12-05: "when I switch between sessions, each session should have its own knight rider bar, position and pip
    // count, and it's not the knight rider bar that is shared across all and changes with the selection OK?"). Keyed
    // by scannerKey: a session's id with kSessionScanner set, or the Tab::id of a tab that shows no session (no server,
    // the primary conversation, Command-N's page before its session is made, whose strip the new session takes on).
    // Sessions not showing are followed each round for when their AI starts and stops working (sessionScanners), and a
    // session that is no longer live (archived) has its scanner dropped.
    struct Scanner {
        unsigned count = 1;
        bool busy = false;
        double changed = -100, started = 0, time = 0;
        double nudged = -100;                   // the last nudge: the flash, and the sweep from the left (ScannerNudge)
        float spread = 0;
        ScannerSpans spans;                     // the lamps the head crosses, by cycle (scanner_glow.h)
        ScannerCount held;                      // the agents working, as the strip shows them (scanner_count_hold)
    };
    static constexpr std::uint64_t kSessionScanner = std::uint64_t(1) << 63;
    std::unordered_map<std::uint64_t, Scanner> scanners;
    // The session tab `tab` (Tab::id) shows, 0 for none (FrameHost: Mirror::session, 0 while Command-N's page waits);
    // unset, every tab's strip is its own, as in a window with no server.
    std::function<std::uint64_t(std::size_t tab)> tabSession;
    // Every live session's look and agents, for the strips of the sessions no tab shows (FrameHost: the state's
    // sessions, as the session menu's lights read them); unset, only the tabs' are followed.
    struct SessionLook {
        std::uint64_t id = 0;
        CursorState state = CursorState::None;
        unsigned agents = 1;
    };
    std::function<std::vector<SessionLook>()> sessionScanners;
    std::unordered_map<std::size_t, std::uint64_t> scannerTabKeys;   // each tab's scanner key at the last round
    // Everything inside a session's output window belongs to that session (Glenn, 2026-12-05: "Everything inside the
    // output window of a session, belongs to that session."; the prompt window is separate: "Notice that the prompt
    // window however, is separate :)"). An AI tab holds the output state of the session it shows (its scroll in
    // `scrolls`, its hide-mode anchor, the notices whose details are open, the find bar and its query); switching the
    // tab to another session keeps the leaving session's here and puts the coming one's back (Builder::followSession),
    // so switching back shows exactly what that session had. Dropped with the session (sessionScanners' live list).
    struct SessionOutput {
        float scroll = -1;                          // kAtEnd
        std::optional<HideAnchor> anchor;
        std::set<std::size_t> details;              // transcript indexes whose details are open (openDetails)
        std::optional<std::string> find;            // the find bar's query, while it was open
    };
    std::unordered_map<std::uint64_t, SessionOutput> sessionOutputs;
    std::unordered_map<std::size_t, std::uint64_t> outputSession;   // tab -> the session whose output state it holds
    std::uint64_t scannerKey(std::size_t tab) const {
        const std::uint64_t session = tabSession ? tabSession(tab) : 0;
        return session != 0 ? (session | kSessionScanner) : std::uint64_t(tab);
    }
    // The scanner the tab draws now (its shown session's), or null when it has drawn none yet.
    Scanner* scannerOf(std::size_t tab) {
        const auto found = scanners.find(scannerKey(tab));
        return found == scanners.end() ? nullptr : &found->second;
    }
    // The empty Enter that interrupts the AI of tab "tab" (Tab::id) at the frame's time: the scanner of the session it
    // shows flashes and its sweep starts again from the left (scanner_glow.h ScannerNudge). A tab with no scanner drawn
    // yet has nothing to flash.
    void nudgeScanner(std::size_t tab) {
        Scanner* found = scannerOf(tab);
        if (found == nullptr) return;
        found->nudged = time;
        found->spans.clear();     // the sweep's cycles count again from the nudge
    }
    double time = 0;                            // the frame's time in seconds, for the busy cursor's breathe
    size_t energyTab = SIZE_MAX;
    std::string energyAccount;
    double tabEnergyTime = -100, accountEnergyTime = -100;
    bool energyAnimating = false;
    unsigned pendingDashStep = 0;
    bool breathing = false;                     // the last round drew a busy cursor: frames go on while it shows
    std::function<std::string_view(std::size_t)> signInFeedback;
    HelpOverlay help;
    std::string problem;                        // why the last prompt was not sent, until one is: a dim line at the
                                                // end of the transcript, never beside the prompt
    // The problem line belongs to the tab (Tab::id) it was written for, as its session's errors do
    // (sync/problem_lines.h, models/ProblemLines.tla): `problem` is the one of the tab showing as of the round's
    // followProblem; another tab's waits in problemLines.away until its tab shows again, and is never drawn in
    // another tab's transcript. problemFor writes one for a tab from outside the round (an upload that ended).
    sync::ProblemLines problemLines;
    void followProblem(std::size_t showing) { sync::followProblem(problem, problemLines, showing); }
    void problemFor(std::size_t tab, std::string text) { sync::problemFor(problem, problemLines, tab, std::move(text)); }
    // With a server (main.cpp --server): Enter and Command-Enter on an AI's tab call this with the tab's position
    // and whether it queues, in place of the model's send and queue; the server's state comes back into the model.
    std::function<void(std::size_t tab, bool queue)> submit;
    // The goal `/goal <text>` sets (server/conversation.star _command): the text after the command, trimmed; empty for
    // any other line, `/goal` alone (its status) and `/goal clear` (or the unlisted `off`) among them. Such a line is a
    // prompt the person sends (the server sends its text to the AI): it blips and shows its bubble on the press.
    static std::string goalSetText(std::string_view line) {
        const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; };
        const auto trim = [&](std::string_view s) {
            while (!s.empty() && space(s.front())) s.remove_prefix(1);
            while (!s.empty() && space(s.back())) s.remove_suffix(1);
            return s;
        };
        line = trim(line);
        if (!line.starts_with("/goal") || (line.size() > 5 && !space(line[5]))) return {};
        const auto text = trim(line.substr(5));
        if (text == "clear" || text == "off") return {};
        return std::string(text);
    }
    std::function<void(std::size_t tabId)> clearOpen;
    std::function<bool()> signOut; // true when the selected account accepted the explicit composer command
    std::function<LimitOffer()> limitOffer;
    std::function<void(const LimitOffer&, const std::string&)> resolveLimit;
    LimitOffer displayedLimit;
    // The limit offer's choices as the selection dialog (view.cpp limitPanel): shown this round, the lit row, the offer
    // it was lit for (a new offer lights its first row), and the offer Escape closed it for (its caption stays, alone).
    bool limitShown = false;
    std::size_t limitHighlight = 0;
    LimitOffer limitLit, limitDismissed;
    bool selectorVisible() const {
        return windowApp.surface.items && !windowApp.surface.items->empty();
    }
    std::optional<AccountPicker> accountPicker;
    std::optional<std::pair<std::size_t, std::string>> dismissedSignIn;
    std::function<std::optional<AccountPicker>(int)> previewAccounts;
    std::function<void(const std::string&)> accountAction;
    std::function<void(const std::string&)> pickerCommand;
    std::function<void(const std::string&)> chooseAccount;
    std::function<void(const std::string&)> accountCommand;
    std::function<std::string()> accountCaption;
    std::function<void(std::string&, std::string&, std::string&)> sessionCapabilities;
    std::function<SignInAccount()> signInAccount; // selected account while its sign-in is available
    std::function<bool()> activateSignIn;        // true when sign-in consumed Enter or a card click
    // Command-V in the prompt: reads the clipboard, whose text comes back as a Paste event through the host, which cuts
    // it to the room the prompt has left (frame_host.h); unset, the text area pastes on its own, uncut.
    std::function<void()> paste;
    // The prompt's pending attachments (frame_host.h FrameHost::attachments): the active tab's are drawn as chips in a
    // strip above the prompt's text, in paste order, each loading, ready or failed (ui_text attachment_*). A chip
    // clicked, or the remove key (ui_keys remove_attachment) pressed with the caret at the start of the prompt and
    // nothing selected, removes it (the last one, by the key) through removeAttachment. Null: no strip.
    const PromptAttachments* attachments = nullptr;
    std::function<void(std::uint64_t)> removeAttachment;
    // Files dropped on the window, as the source the drop names (valid during the round): read as attachments.
    std::function<void(PrAppDataSource)> dropFiles;
    // Text dropped on the window (not files): read from the source and pasted into the prompt (pasteAsQuote).
    std::function<void(PrAppDataSource)> dropText;
    // Text cut to fit the prompt (kPromptBytes): one dim line at the end of the transcript of the AI's tab it was
    // cut on (`cutTab`, by Tab::id), saying how much was left out (cutLine), until that draft changes. The transcript
    // goes to its end once to show it (`cutFollow`). While the cut text is on its way into the prompt (`cutComing`, a
    // Paste event for the next frame), the change it makes is not a change of the draft; once it is in, `cutDraft` is
    // the draft the line stands for.
    std::string cut;
    std::size_t cutTab = ~std::size_t(0);
    std::string cutDraft;
    bool cutComing = false;
    bool cutFollow = false;
    bool connecting = false;                    // derived from the link phase, never from its status wording
    // The server is lost (sync/disconnected.h, FrameHost::stepDisconnect): the dashboard and AI tabs show the
    // "Disconnected" card (disconnectedCard, its node in the last round; none, kPrLayoutNodeNone).
    bool disconnected = false;
    PrLayoutNode disconnectedCard = kPrLayoutNodeNone;
    // The last modal outline drawn (Builder::modalOutline): its own box over the card, its width in pixels, its colour, and the
    // caret's light level it was drawn at. Read by the tests.
    struct ModalOutline {
        PrLayoutNode node = kPrLayoutNodeNone;
        float width = 0;
        PrColor ink{};
        uint8_t level = 0;
    } modalOutlineDrawn;
    // Every popup drawn in the last round, by its kind and its card's node: each one is in the window's middle (view.cpp
    // popupLayer, and Prax's centred dialogs).
    struct Popup {
        std::string kind;
        PrLayoutNode card = kPrLayoutNodeNone;
        PrLayoutNode layer = kPrLayoutNodeNone;     // what places it: a whole-window layer (centreOverWholeWindow), or
                                                    // Prax's overlay for modalLayer's modals; none, placed some other way
    };
    std::vector<Popup> popups;
    // The server refused this window, or this window the server, for their wire formats (sync/formats.h, LinkState
    // refused): the one line that says which side to update, shown in the same centred card over the dashboard and AI
    // tabs (its node is disconnectedCard too); empty, none. It stands in place of the "Disconnected" card.
    std::string refusal;
    // The phone's form (docs/voice.md): the device's idiom ("desktop", "pad" or "phone"), which the client policy reads
    // as ui.idiom to choose its panels, and whether the phone shows its menu of tabs (ui.menu) rather than one tab.
    std::string idiom = "desktop";
    // A touch screen's window (iOS, Android): the menu under an AI's tab is the double-tap account menu with the touch
    // forms of the keys (routeAccountMenu); elsewhere it is the pointer's session menu (routeSessionMenu) and a
    // double-click on the tab opens no account menu (Glenn, 2026-12-04).
    bool touchScreen = false;
    bool phoneMenu = true;
    VoicePanel* voice = nullptr;
    // The phone's list of AIs: its scroll under the finger, and its viewport and content from the last layout (their
    // heights give the scroll's range; the viewport's bounds which presses it takes).
    FingerScroll menuScroll;
    // The list drew this frame: a finger's drag over the window is the list's own (FingerScroll, by its pointer), so
    // the iOS window asks Prax for no touch pans (main_ios.cpp). Cleared before each frame's build.
    bool menuShown = false;
    // On a touch screen (phone or tablet, any OS), whether a finger's drag pans this frame: everywhere (the transcript,
    // the Dashboard, the pickers, help), never selecting text (ChatSelection), except over the phone's list of AIs,
    // which a finger scrolls itself. The platform's window code hands it to Prax (prUiSetTouchPans) after each layout.
    bool touchPans() const { return !menuShown; }
    PrLayoutNode menuViewport = kPrLayoutNodeNone;
    PrLayoutNode menuContent = kPrLayoutNodeNone;
    PrLayoutNode promptMic = kPrLayoutNodeNone;  // the phone prompt's microphone, inside the prompt's box
    // An AI's page on the phone: its back chevron and its title, centred on the window's width under the chevron; the
    // title as shown (shortened with an ellipsis to the room both sides of the chevron leave) and its full text.
    PrLayoutNode phoneBackButton = kPrLayoutNodeNone;
    PrLayoutNode phoneTitle = kPrLayoutNodeNone;
    PrLayoutNode phoneTitleRoom = kPrLayoutNodeNone;
    std::string phoneTitleFull, phoneTitleShown;
    bool phoneTitleFitting = false;             // the shown title was shortened this frame: lay out again
    bool promptOpen = true;                     // false: no prompt on an AI's tab (before the server is reached)
    std::string status;                         // one plain line where the prompt stands (the link's state); empty,
                                                // none
    std::function<void(const Tab&)> dismissAI; // local close; the server still owns the AI and session
    std::function<void()> restoreTabLayout;      // after the effective group policy is installed
    std::function<void()> moved;                // after a drag moved a tab: saves the order (tab_order.h)
    std::function<void()> selected;             // after a round that changed the selected tab (by Tab::id), the
                                                // first round included: saves the selection (tab_order.h)
    std::optional<std::size_t> pendingBoardId;
    std::size_t selectedId = ~std::size_t(0);   // the Tab::id selected at the end of the last round
    std::function<void()> scaled;               // after a frame's start applied a new text scale (look->textSteps),
                                                // the first one included: saves it (tab_order.h)
    Secrets* secrets = nullptr;                 // the secret dialog's requests and field; unset, none ever shows
    ServerChoice* serverChoice = nullptr;       // the server dialog (iOS); unset, it never shows
    bool serverShown = false;                   // the server dialog showed last round
    std::uint64_t secretShown = 0;              // the request the dialog showed last round (0: none)
    std::size_t vaultSelection = 0;
    PrLayoutNode secretField = kPrLayoutNodeNone;   // its field, as the last round built it
    bool stillModalOutline = false;             // the modal outline held lit (--ask-code's screenshot), never pulsing
    // Every text field the last round built (the prompt, the find bar's, a dialog's, a native tab's text area), so that a
    // key for the focused one is read as mac mode has it (FrameHost::editKeyTaken). A field that edits a value has no
    // PrTextEditView, so prUiTextEditView cannot tell it from any other focused node.
    std::vector<PrLayoutNode> textFields;
    // Each AI's transcript scroll from the top in px, by Tab::id, kept while another shows; kAtEnd while it showed
    // its newest entry, where it follows what arrives.
    static constexpr float kAtEnd = -1;
    std::vector<float> scrolls;
    std::optional<std::size_t> followEndTab; // a prompt action requests the newest transcript before the next layout
    // Counts the window's frames (beginWindowFrame): 0 in a window that never begins one, where every round declares the
    // whole overscan at once (declareItems).
    std::uint64_t frameSerial = 0;
    std::uint64_t findUnitsFrame = 0;
    bool wholeEntries = false;          // tests only: every entry laid out whole, none by its pieces (EntryPiece)   // the frame whose budget of the find bar's units was spent (kFindUnitBytes)
    std::vector<TranscriptItems> items;         // each AI's transcript as laid out, by Tab::id
    std::vector<TranscriptItems> hiddenItems;   // the same in hide mode, kept apart so each mode keeps its heights
    // Hide mode (docs/policy.md, "Hide mode"; Command-H, the policy's hide_mode command): one setting for every AI's
    // tab. main.cpp sets it from the saved choice (tab_order.h loadHideMode: on when nothing is saved); unset here, so
    // a window made without a home shows everything.
    bool hideMode = false;
    std::function<void()> hideModeChanged;      // after the key changed it: saves it (tab_order.h saveHideMode)
    std::vector<std::optional<HideAnchor>> hideAnchors; // by Tab::id: where its view stands again after a change
    bool findStale = false;                     // the find bar counts its matches again (the entries it searches changed)
    std::size_t shown = ~std::size_t(0);        // the AI (Tab::id) the transcript showed last round
    std::size_t prompted = ~std::size_t(0);     // the AI (Tab::id) whose draft the prompt edited last round
    std::optional<std::uint32_t> promptCaret;   // where the caret goes when the draft comes back (a quote's end); its end
                                                // when none
    std::size_t terminalShown = ~std::size_t(0); // the terminal (Tab::id) shown last round
    // Terminals whose tab Command-W closed and whose shell is kept, to come back with Command-Shift-T (terminal_undo.h):
    // each round services them unseen, and ends each once its shell ended or the window answer's
    // terminal_undo_close_seconds are past.
    ClosedTerminals closedTerminals;
    uint32_t promptRows = 1;                    // lines of text the prompt showed at the last layout
    PrLayoutNode prompt = kPrLayoutNodeNone;    // the prompt's text area, as the last round built it
    PrLayoutNode promptBox = kPrLayoutNodeNone; // the rounded box that holds the text area
    PrLayoutNode goalBox = kPrLayoutNodeNone;   // the active goal's outlined box over the output area, this round (goalOverlay)
    PrLayoutNode conversation = kPrLayoutNodeNone;
    PrLayoutNode transcript = kPrLayoutNodeNone; // the transcript's scroller, as the last round built it
    PrLayoutNode boardBox = kPrLayoutNodeNone;  // the box that holds the sprint tab's page, as the last round built it
    HitchDetector* hitch = nullptr;             // names each terminal tab's update and show as a phase; null, none
    // The client lock (client_lock.h): set while the window is locked. A round then builds the lock screen alone, its
    // title and message: no tab strip, no AI tabs or their names, no transcript or prompt, no terminal, no Dashboard,
    // no dialog. The terminals' shells and the board keep running unseen (each round services them as hidden). Return
    // or a click on it calls `unlock` (asks the system again); Escape hides the overlay (`hide`).
    struct LockScreen {
        std::string title;
        std::string message;
    };
    std::optional<LockScreen> lockScreen;
    std::function<void()> unlock;
};

// The "Disconnected" card is modal within its tab (Glenn, 2026-11-30: "Disconnected popup should be *MODAL*", "Modal
// within the current tab. I can still switch to other tabs, cmd-t, cmd-w", "ESC", "cmd-~", "but nothing else really."):
// true while the card (or a refusal's, in its place) stands over the tab that shows, a dashboard's or an AI's. Then
// nothing typed, pasted, clicked or scrolled reaches that tab (FrameHost::event lets through only the tab strip, the
// keys that choose a tab, Command-T, Command-W, Command-Escape and Escape); its prompt has no focus and no caret, keeps
// its text and sends nothing; and its dashboard holds the page it drew (Board::hold). A terminal's tab is never held.
inline bool disconnectedHolds(const View& view) {
    if ((!view.disconnected && view.refusal.empty()) || view.model == nullptr || view.model->tab_count() == 0)
        return false;
    return sync::disconnectCovers(view.model->tab(view.model->active()).kind);
}
// The banner's texture source, opened from the bytes the program carries the first time it is asked for: null if it
// did not open.
const PrTextureSource* helpBannerSource(View& view, PrTextureCache* textures);


// Opens the help sheet from the client policy's help event (view.application), at its top: false, with view.problem
// saying why, when the policy gives none. Closes it.
bool openHelp(View& view);
void closeHelp(View& view);
// An input event while the help sheet is open (FrameHost::event): Escape alone closes it; the arrows, Page
// Up and Down, Home and End, the space bar and a wheel or trackpad scroll it; everything else goes nowhere. True: the
// sheet took it (always, for input).
bool helpInput(View& view, PrUi* ui, const PrAppEvent& e);

// Every modal popup that Escape (the policy's `ui_keys.dismiss`) backs out of, by kind, topmost first: the help sheet,
// the secret and server dialogs, the signed-in accounts and /logout dialogs, the /account card, and the account selector
// (the model and effort pickers, the signed-out sign-in card, or the account picker however it shows). One list with
// kPopupKinds: each kind here is a kPopupKinds kind, the same name the placement and outline tests use, so a modal is centred
// (centreOverWholeWindow), outlined (modalOutline) and dismissed (dismissModal) under one name. The popups that have no
// cancel (the Disconnected card, the lock screen, the lone centred lines) are not here: Escape hides the overlay over
// them, as ever. The Escape test (tests/window/test_modal_escape.cpp) walks every kind and holds both lists together; a
// new modal names its kind in both.
inline constexpr const char* kModalKinds[] = {"help", "secret", "server", "account_dialog", "account_modal",
    "account_selector", "modal", "archived", "limit"};
// The topmost modal that shows (a kModalKinds entry), or null when none does.
const char* openModal(const View& view);
// Escape out of a modal: the one path every modal's Escape goes through (Glenn, 2026-12-03: "Feels like we should have
// a consistent sound when you esc backout of a modal popup"). On the key event itself, before anything else is done,
// it plays `sounds.cancel` once (through View::chirp, so /quiet and the lock mute it as every cue), then closes the
// topmost modal as that modal's own Escape did: nothing is chosen, sent or changed. False, and silent, with no modal.
bool dismissModal(View& view, PrUi* ui);
// Opens the policy's modal `id` (window_app.h ModalSpec) over the tab in front, for `subject` and with its {name}
// fields; false, and nothing shows, when the policy declares no such modal.
bool openModalCard(View& view, std::string id, std::uint64_t subject = 0, std::map<std::string, std::string> fields = {});
// Answers the modal that shows: yes runs its declaration's action, no forgets it. Either takes it down at once, and
// plays the modals' cue for it (modalCue) unless `cue` is false (dismissModal has played it on the key).
void answerModal(View& view, bool yes, bool cue = true);
// The one pair of cues every modal plays (Glenn, 2026-12-04: "there should be a standard sound when pressing enter on the
// accept close session, and the esc close session, shared across all dialogs when you go enter, vs. esc"): accepting
// (Enter, yes, a pick) plays sounds.confirm, backing out (Escape, no) sounds.cancel, once, on the input. A policy modal's
// yes plays its declaration's accept_cue: "confirm", or "select", the generic selection sound (sounds.select; Glenn,
// 2026-12-05, of "Archive <session name>?").
void modalCue(View& view, bool accept, std::string_view acceptCue = "confirm");

// The most a prompt holds, in bytes: the server's text limit (sync/hub.h Limits::text), past which the server refuses a
// prompt anyway. A text area relays out the whole of its text at each edit, so a prompt of a megabyte took 100 ms a
// keystroke; within this it stays well inside a frame.
constexpr std::size_t kPromptBytes = 32 * 1024;

// The line the transcript ends with after text of `given` bytes was cut to `kept` to fit the prompt, e.g. "1,015,808 of
// 1,048,576 bytes were left out: the prompt holds 32 KB."
std::string cutLine(std::size_t given, std::size_t kept);

// The bytes the prompt of the AI's tab that shows can still take: kPromptBytes less its draft, plus the bytes
// selected in it (`ui`'s selection of view.prompt), which what comes in replaces. Zero on any other tab.
std::size_t promptRoom(const View& view, PrUi* ui);

// Notes that text of `given` bytes was cut to `kept` on the AI's tab that shows (View::cut): `coming`, the kept text
// is still on its way into the prompt.
void promptCut(View& view, std::size_t given, std::size_t kept, bool coming);

// The longest prefix of `text` of at most `room` bytes that ends on a whole UTF-8 character.
PrStringView cutText(PrStringView text, std::size_t room);

// Called at the start of each frame, before its rounds: applies a text scale the keys asked for in the last frame to the
// look and the kit's theme (which changes only between rounds). Returns true if it changed the scale.
bool beginWindowFrame(View& view, PrKit* kit, PrFontSet* fonts);

// True if a text scale is asked for and not yet applied, a busy cursor breathes, or cut text is on its way into the
// prompt: another frame would show something different.
bool windowWantsFrame(const View& view);

// Declares the whole window for one round under `parent`, or as the root if `parent` is kPrLayoutNodeNone, and applies
// the round's input: tab clicks and drags (reordering), Command-1 to Command-0 (by position), the text scale's keys,
// Command-T (a terminal tab) and Command-W (closes a terminal tab), on an AI's or the sprint tab Escape (hide), and
// on an AI's tab Command-Escape (stop), the prompt's edits, and its Enter and Command-Enter. The sprint tab stands
// first in a strip of its own, which nothing is dragged into or out of, and shows its page (or the line that says why
// there is none) with no prompt. A terminal tab shows its terminal in place of the transcript and the prompt; terminals
// that do not show are serviced, and one whose shell ended closes.
std::vector<std::string> selectedReplyParts(View& view, size_t entry);
// `text` into the active AI tab's draft as a Markdown quote (quoteForPrompt: "> " lines, then two line feeds), at the
// prompt's caret when `atCaret` (Enter on an output selection), else at the draft's end (a double-click on a
// transcript paragraph); the caret goes after the quote, the prompt takes the focus, and nothing is sent.
void quoteIntoPrompt(View& view, PrUi* ui, std::string_view text, bool atCaret);
// Text pasted (or dropped) into an AI tab's prompt, as a quote: quoteIntoPrompt at the caret, the one path a
// double-click quote takes (Glenn, 2026-12-05: "This way double click quote, and cut and paste have the same exact
// feel."). False, and nothing done, when ui_flags.paste_as_quote is off, the tab is not an AI's, the text is blank, or
// it is a quote already (its first line starts with `>`: a cut of the prompt's own quote goes back as it was); the
// paste then goes in as typed.
bool pasteAsQuote(View& view, PrUi* ui, std::string_view text);
// The one exception (Glenn, 2026-12-05: "OK an exception. When I paste a link, it'd by nice if it weren't quoted...."):
// text that is, trimmed of the whitespace around it, one link and nothing else on one line, as the transcript finds
// links (chatLinks), goes in plain at the caret as typed. The link, trimmed, or none: ui_flags.paste_link_plain off,
// several lines, several links, or any word beside the link.
std::optional<std::string_view> plainPastedLink(const View& view, std::string_view text);
// The active tab's draft as the prompt shows it (prompt_quotes.h), made again when the draft changed.
const PromptShown& promptShownOf(View& view, const std::string& draft);
bool routePromptPointer(View& view, PrUi* ui, const PrAppEvent& event);
// The prompt's history (prompt_history.h), ahead of the text area: true when the key was the history's. In an AI tab
// whose prompt has the focus, with no menu, modal, find bar or picker over it (FrameHost::route has taken those first),
// ui_keys history_previous (Up) in an empty prompt recalls the newest prompt the person sent in the session the tab
// shows, and history_previous and history_next (Down) step through them while the prompt holds the unedited entry; the
// text shows in the frame of the press, the caret at its end. Off with ui_flags prompt_history; a held key repeats
// unless ui_flags prompt_history_repeat is off. The dismiss key ends a browse and goes on to what it does.
bool routePromptHistory(View& view, PrUi* ui, const PrAppEvent& event);
// The session menu's gesture (session_menu.h), ahead of the tree: true when the event is the menu's. One click on the
// selected AI's tab opens the menu; a sideways drag past the threshold becomes the tab's move, given to the tree as a
// press at the origin and the movement; a click on a row, or Enter on the lit row, shows that session; Up and Down
// light a row, wrapping; Escape, or a click off the rows, closes it. While it is open it is modal for keys: the window's
// Command-Up/Down chord moves the light as Up and Down do, any other key is taken and does nothing, and nothing typed,
// pasted or composed reaches the prompt. On a touch screen it takes the keys alone, and a press anywhere closes it.
bool routeSessionMenu(View& view, PrUi* ui, const PrAppEvent& event);
// The image menu's gesture (image_copy.h), ahead of the selection: true when the event is the menu's. A right press on
// a reply's image in an AI tab's transcript opens it at the pointer (ui_flags image_copy); a lift or click on its row,
// or Enter with the row lit, copies the image (copyImage); Escape, a press off it or a scroll closes it with nothing
// done. While it shows it is modal for keys.
bool routeImageMenu(View& view, PrUi* ui, const PrAppEvent& event);
// A finger held still on a reply's image copies it (touch screens; ui_style image_long_press_ms): fed every pointer
// event (never taking one: a tap, a double tap and a scroll go on as ever) and ticked each frame with the frame's time.
void routeImageLongPress(View& view, PrUi* ui, const PrAppEvent& event);
void tickImageLongPress(View& view, PrUi* ui, double now);
// Copies a reply's image: its original bytes, as the server read them, through copyClip (or its words through copy
// where there is no copyClip), and on the copy the selection bloop (sounds.select) once and the image's flash. True when it was written.
bool copyImage(View& view, const ClipImage& image, PrLayoutNode box = kPrLayoutNodeNone);
// A double-click on a reply's image (ui_flags image_quote): its original bytes become an attachment of the AI tab's
// draft, as a pasted image does, the draft's text and the clipboard untouched; the prompt takes the focus.
void quoteImageIntoPrompt(View& view, PrUi* ui, const ClipImage& image,
                          const std::function<bool(std::string, std::string)>& stage);
// Command-Up (`step` -1) or Command-Down (1), the window's binding: a closed session menu opens under the selected AI's
// tab, as `tree`'s last layout placed the tab, with the shown session lit and nothing picked, one session or many; an
// open one moves its light one row, wrapping. True when the menu took it. (Glenn, 2026-12-04: "OK cmd-up/down should
// show the menu under the AI, and select it there, so i know which session i'm using".)
bool commandSessionMenu(View& view, PrLayoutTree* tree, int step);
// A Command tab key selected a tab (`moved`: to another one) with the session menu open, or following since such a key
// found it open: the menu opens under the tab when it is an AI's, and none shows otherwise (ui_flags
// session_menu_follows_tab_step; session_menu.h SessionMenuGesture::tabStep).
void followSessionMenu(View& view, PrLayoutTree* tree, bool moved);
// The account menu's gesture (account_menu.h), ahead of the tree, on a touch screen only (View::touchScreen):
// true when the event is the menu's. A double tap held on the active AI's tab (the phone's AI name) opens the menu; a
// sideways drag past the threshold becomes the tab's move, given to the tree as a press at the origin and the movement;
// a lift on a row chooses it.
bool routeAccountMenu(View& view, PrUi* ui, const PrAppEvent& event);
// Opens a dialog on the active AI's tab: Account (the signed-in accounts, reached by no command), Select (/account)
// or Logout (/logout). False, with
// view.problem saying why, when there is nothing to show.
bool openAccountDialog(View& view, AccountMenuView::Dialog dialog);
void buildWindow(View& view, PrKit* kit, PrLayoutNode parent);

} // namespace nexus
