#include "pr/app_select.h"
#include "pr/app_device.h"
#include "pr/gpu_select.h"
#include "pr/draw_select.h"
#include "pr/compress_select.h"
#include "pr/image_select.h"
// nexus: one person and several AIs ("ais") in one window. Layer 1 is the window only: tabs, transcripts and the
// prompt, with nothing connected to any AI yet.
//
// main() is the composition root: it makes the model, and either runs the window as a Prax Studio
// application of one Studio window (pr/studio_app.h, pr/studio_window.h) or lays the same tree out offscreen and writes
// one frame to a PNG (--screenshot).
//
// The window is the overlay: Prax's Overlay window (a borderless panel above other apps, on every Space and beside
// fullscreen apps) with a Transparent backdrop, in an Accessory app (no Dock icon), shown and hidden by Prax's global
// hotkey (style.h kOverlayHotkey) and by Escape, and hidden when it loses the keyboard, as overlay.h's rules say.
// platform.h makes it cover the whole screen, menu bar included, which Prax does not. --windowed gives a normal
// opaque window, where Escape does nothing. --print-window-config prints what the overlay asks of Prax and exits.
//
// The live window uses the signed-in OS session: no additional Nexus unlock prompt or idle relock.
// --locked retains the lock-screen screenshot fixture; it never changes live access.
//
// Command-T opens a terminal tab (terminals.h) running the login shell in the home directory; --demo-terminal makes the
// screenshot show one after a command has printed. The terminal tabs open at quit come back at launch, in their order,
// each a new login shell in the directory its shell last worked in (tab_order.h).
//
// The first tabs are the server's dashboards (sync/dashboards.h), one tab each, labelled with its name; with none, there is
// no dashboard tab. A dashboard's tab shows the page at the address the server gives for it (board.h, frame_host.h
// takeDashboards); the window looks up no address itself. The AI tabs are the server's AIs (frame_host.h
// takeAIs), in the order the person last left them. The window opens on the tab selected when it last quit
// (tab_order.h), or the first tab if that tab is gone or nothing is saved; --tab N opens tab N, and a screenshot
// without --tab shows the first tab. The text scale (Command-plus and Command-minus) is saved as it changes and comes
// back at launch.
// --backdrop draws the screenshot see-through,
// as the overlay is, over coloured stripes in place of the screen behind it.
//
// --server HOST gives the window its AIs and their sessions: the window runs `nexus-server new` on HOST over ssh,
// takes a tab for each AI in the server's list, as AIs come and go, asks for a session with each (the server
// makes one for an AI that has none), and keeps in step with it over
// mosh's transport (link/client.h). Each AI tab shows its AI's first session, the window's own choice. A prompt
// goes to that session, and the transcripts and queues show what the server holds (sync/mirror.h). Until the server is
// first heard there is no prompt, only the line that says the window is connecting (or why it could not); afterwards
// nothing is drawn around the prompt, and the state cursor under the last text says what the server's state is
// (cursor.h, client.h cursorOf): busy, idle, down, or grey while the window has lost the server. The AI's open
// entry is drawn as it grows, tool calls as one compact line each, and Command-Escape sends a stop the server decides.
// --server-command WORDS (or the config's server-command) is what the window runs there in place of `nexus-server new`:
// the mock's command, which reaches a server of fake AIs (docs/mock.md).
//
// --state FILE draws the screenshot's AI tabs from a server's state file (sync/sessions.h stateFile; the AIs
// layer's functional test writes them from the fake driver: tests/server/drivers_functional.cpp, case window), as the
// window shows it once the server is heard; --lost draws it as the window does once it has lost the server. It draws
// from the file alone: no home, no config, no saved tab order, and no sprint board; the AI tabs are the state's
// AIs (sync/client.h aisOf: its list, or the AIs of its sessions in order of session id). It draws every entry, as
// hide mode off does; --hide-mode draws it with hide mode on, as a window starts by default.
//
// --demo-image FILE.png (a screenshot only) adds, in the active AI tab, a person's message holding that image
// followed by a line of text, as a pasted image is sent (View::keepSentPicture): the image's place above its text.
// --demo-image-alone FILE.png adds a person's message holding only that image; --demo-pending FILE (repeatable) puts
// FILE above the prompt, waiting to go with the next message; --demo-held TEXT holds TEXT (the queued bubble).
//
// Usage: nexus [--windowed] [--tab N] [--demo] [--demo-terminal] [--demo-image FILE.png] [--demo-image-alone FILE.png]
//              [--demo-pending FILE] [--demo-held TEXT]
//              [--screenshot PATH.png [--backdrop] [--locked]
//              [--state FILE [--lost] [--hide-mode]]] [--bench FRAMES] [--print-window-config] [--server HOST]
//              [--server-command WORDS]

#include "pr/png.h"
#include "pr/compress_select.h"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <map>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "pr/app_data.h"
#include "pr/app_shell.h"
#include "pr/compress_select.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/file.h"
#include "pr/font_set.h"
#include "pr/gpu.h"
#include "pr/image.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/layout_scene.h"
#include "pr/studio_app.h"
#include "pr/studio_window.h"
#include "pr/text.h"
#include "pr/time.h"
#include "pr/ui.h"

#include "board.h"
#include "paste_read.h"
#include "client_home.h"
#include "client_lock.h"
#include "client_restart.h"
#include "client_lock_platform.h"
#include "window_lock.h"
#include "font_prefetch.h"
#include "frame_host.h"
#include "remote.h"
#include "sprint.h"
#include "hitch.h"
#include "frame_trace.h"
#include "model.h"
#include "no_core.h"
#include "offscreen.h"
#include "overlay.h"
#include "toggle_frame.h"
#include "toggle_motion.h"
#if defined(__linux__)
#include "hotkey_portal.h"
#include "overlay_toggle.h"
#endif
#include "platform.h"
#if NEXUS_MACOS
#include "key_forward.h"
#endif
#include "style.h"
#include "tab_order.h"
#include "terminals.h"
#include "terminal_launch.h"
#include "url_opener.h"
#include "view.h"
#include "ui_sounds.h"
#include "policy/stale.h"

// The window's live link to nexus-server: over mosh from this process (NEXUS_LINK, macOS and Linux), or on Windows
// through nexus-link-relay inside WSL2 (NEXUS_RELAY, src/relay/relay_port.h).
#if NEXUS_LINK || NEXUS_RELAY
#define NEXUS_LIVE_LINK 1
#else
#define NEXUS_LIVE_LINK 0
#endif

#if NEXUS_LINK
#include "link/bootstrap.h"
#include "link/client_port.h"
#endif
#if NEXUS_RELAY
#include "launch_paths.h"
#include "relay/relay_port.h"
#endif
#if NEXUS_LIVE_LINK
#include "sync/client.h"
#include "sync/hub.h"
#include "sync/mirror.h"
#include "sync/wire.h"
#endif

#if defined(__APPLE__)
#include "client_reload.h"
#include "pr/ui_records.h"
#endif

namespace {

using namespace nexus;

// Frame times from the Studio window's trace, in milliseconds.
struct FrameStats {
    unsigned frames = 0;
    double total = 0;       // the whole frame, swap chain wait included
    double work = 0;        // the frame less the swap chain wait: rounds, scene, play and render
    double worstTotal = 0;
    double worstWork = 0;
};

struct App {
    Model* model = nullptr;
    View view;
    UiSounds sounds;    // the window's sounds, the path every client shares (ui_sounds.h)
    void play(const Chirp& cue) { sounds.play(cue); }
    Look look;
    PrFontSet* fonts = nullptr;
    bool overlay = true;            // the overlay window; --windowed gives a normal window
    PrStudioWindow* window = nullptr;   // from open() to close(); the overlay's from start()
    const PrStudioWindowDesc* overlayWindow = nullptr;  // the overlay's window, which start() creates
    bool preparingReveal = false;
    bool revealFrameReady = false;
    std::optional<uint64_t> boardRevealStep;
    bool opened = false;            // open() ran for the window
    bool stopping = false;          // the run's shutdown has begun
#if defined(_WIN32)
    bool otherProgramActive = false;    // another program came to the front while the overlay showed (platform.h)
#endif
    bool appSwitched = false;           // the person used the OS's app switcher (platform.h watchAppSwitcher), or a
                                        // listed launcher opened over the overlay (watchLaunchers)
#if defined(__linux__)
    SwitchOnLoss switchOnLoss;          // Linux's switcher signal: the keyboard lost with Alt or Super held (overlay.h)
#endif
    bool failed = false;            // Prax closed the overlay's window before it opened (overlayCloseFailed)
    uint64_t hotkeyGeneration = 0;
    PrAppHotkey registeredHotkey{};
    void* keyForward = nullptr;     // the Command-Escape monitor (key_forward.h), macOS only
#if defined(__linux__)
    // The overlay's hotkey on Linux: the desktop's shortcut runs `nexus --toggle`, which asks here (overlay_toggle.h).
    std::unique_ptr<OverlayToggle> toggle;
    // And the desktop's GlobalShortcuts portal, where it has one (hotkey_portal.h): its activations are presses too.
    std::unique_ptr<PortalHotkey> portalHotkey;
    std::string home;               // the client home, where the toggle's socket is
#endif
    OverlayRules rules;             // when the overlay shows and hides (overlay.h)
    ToggleMotion motion;            // the system hotkey's zoom and fade (toggle_motion.h), on every desktop
    // The backdrop the overlay's window shows (PrAppFrame::backdrop; at first the one it was made with): on Windows and
    // Linux the toggle's zoom and fade is drawn in nexus's frame, which needs one that presents alpha (toggle_frame.h).
    PrAppWindowBackdrop shownBackdrop = PrAppWindowBackdrop_Opaque;
    bool toggleAtOnceSaid = false;  // the line saying the toggle is at once over this backdrop, said once
    bool demoTerminal = false;      // --demo-terminal: the screenshot shows a terminal tab after a command
    std::unique_ptr<PromptAttachments> demoPending;     // --demo-pending: the attachments shown above the prompt
    bool backdrop = false;          // --backdrop: the screenshot is see-through over stripes
    bool sessionMenuShot = false;   // --session-menu: the screenshot shows the session menu open (routeSessionMenu)
    bool archiveShot = false;       // --archive-ask: the screenshot shows Command-W's modal (view.cpp modalCard)
    std::unique_ptr<PraxTerminals> terminals;   // over the window's kit, from open() to close()
    std::vector<Machine> machines;  // the fleet's machines, which name a terminal tab in ssh to one (remote.h)
    std::unique_ptr<PraxBoard> board;           // the sprint tab's page, over the window's kit, from open() to close()
    // The sign-in page and the board's links, opened in the system's browser off the frame thread, open() to close().
    std::unique_ptr<UrlOpener> urls;
    bool statePages = true;         // false with --state: a screenshot of a state file loads no dashboard's page
    unsigned bench = 0;     // with --bench, frames to draw back to back before stopping
    FrameStats stats;
    FrameTrace frameTrace;
    // Kept across launches (tab_order.h); a screenshot keeps nothing. The terminal tabs reopened at launch, by Tab::id,
    // with the directory each starts in, are opened with the window.
    bool keep = false;
    const TabOrderStore* terminalStore = nullptr;
    const TabOrderStore* selectionStore = nullptr;
    std::vector<std::pair<std::size_t, std::string>> reopen;
    std::atomic<bool> browserMissing{false};   // the opener's thread found no browser (url_opener.h unopened)
    std::atomic<PrApp*> wakeApp{nullptr};   // while the window is open: for the link's thread to wake it
    // What the window does around the view each frame (frame_host.h): the kept preferences, the link, the terminals
    // and the board; and the hitch detector, always on, measuring each frame against the display's budget.
    FrameHost host;
#if defined(__APPLE__)
    ClientReload reload;
    const ClientModule* module = nullptr;
#endif
    HitchDetector hitch{HitchClock{[](void*) { return prTimeMonotonicMilliseconds(); }, nullptr},
        HitchLog{[](void*, const char* line) { std::fprintf(stderr, "%s\n", line); }, nullptr}};
    // Only the explicit --locked screenshot fixture owns a lock. A live client uses the signed-in OS session.
    std::unique_ptr<WindowLock> lock;
    // Answers and events from other threads, taken at the next wake of `app` (from start()). Shared with what posts
    // them, so that an answer the system gives after the window has gone lands in the inbox, not in a freed App.
    struct LockInbox {
        LockMailbox mail;
        std::atomic<PrApp*> app{nullptr};
    };
    std::shared_ptr<LockInbox> lockInbox = std::make_shared<LockInbox>();
    std::unique_ptr<LockEvents> lockEvents;     // the events Prax does not report, from start()
#if NEXUS_LIVE_LINK
    std::unique_ptr<LinkPort> link;
#endif
    // /restart (client_restart.h). The old window's side: the rules over this process's ports, and the new window
    // it started. The new window's side: its end of the socket (Windows: the pipe), and what the old window showed.
    std::unique_ptr<ClientRestart> restart;
    std::unique_ptr<RestartChild> restartChild;
    RestartParent restartFrom;
    std::optional<RestartState> restored;
    double restartShowUntil = 0;
};

// The hitch budget from the main display's refresh rate (120 Hz on ProMotion), or 120 Hz when Prax gives none.
void setBudget(App& a, PrApp* app) {
    PrAppDisplayInfo info{};
    a.hitch.setRefreshRate(app != nullptr && prAppDisplays(app, &info, 1) != 0 ? double(info.refreshRate) : 0);
}

App& appOf(void* context) {
    return *static_cast<App*>(context);
}

// The overlay's tags: its hotkey's, and the timer of the key check after each show.
constexpr uint64_t kHotkeyTag = 1;
constexpr uint64_t kKeyCheckTag = 2;
constexpr uint64_t kPolicyCheckTag = 3;
// The client lock's idle check (ClientLock::tick), and how often it runs: a window locks within this of its timeout.
constexpr uint64_t kLockTickTag = 4;
constexpr uint64_t kClockTickTag = 5;
// /restart: the old window's poll of the new one, and the new window's wait for the old one to end before it shows.
constexpr uint64_t kRestartTag = 6;
constexpr uint64_t kRestartShowTag = 7;
constexpr double kRestartPollSeconds = 0.05;
constexpr double kLockTickSeconds = 5;
// How long after a show the overlay must have the keyboard. Not measured: Prax gives an overlay the keyboard within
// prAppWindowFocus, so this only has to outlast the frames that report it (a guess, as the earlier code's was).
constexpr double kKeyCheckSeconds = 0.5;
#if NEXUS_LIVE_LINK
// How long a --tab past the launch's tabs waits for the server's AIs. Not measured: the link's bootstrap (ssh, then
// nexus-server's start) takes a few seconds on the fleet, and this leaves room for a slow one.
constexpr int kTabWaitSeconds = 20;
#endif

PrAppWindowBackdrop overlayBackdrop(bool blur) {
    return static_cast<PrAppWindowBackdrop>(blur ? PrAppWindowBackdrop_Blur : PrAppWindowBackdrop_Transparent);
}

// The client lock's time: seconds on the monotonic clock (ClientLock takes time as an argument).
double lockNow() {
    return double(prTimeMonotonicMilliseconds()) / 1000.0;
}

// The system hotkey's zoom and fade, live from the profile (ui_style overlay_show_seconds, overlay_hide_seconds,
// overlay_scale_from; toggle_motion.h).
ToggleTiming toggleTiming(const App& a) {
    const auto& ui = a.view.windowApp.surface.ui;
    return {ui.overlay_show_seconds, ui.overlay_hide_seconds, ui.overlay_scale_from};
}

// The window's scale about its centre, on macOS (platform.h scaleOverlay); elsewhere the window is always whole, and
// nexus's frame carries the scale (applyLook).
void scaleWindow(PrAppWindow* window, double scale) {
#if NEXUS_MACOS
    PrSurface surface{};
    if (prAppWindowSurface(window, &surface) == PrStatus_Ok) scaleOverlay(surface, scale);
#else
    (void)window;
    (void)scale;
#endif
}

// The look the toggle gives the window: its alpha and its scale. macOS: the window's own, on the window server. Windows
// and Linux: nexus's own frame is drawn at the look (View::toggleLook), the window whole while any of it is seen and
// transparent while a show is veiled (toggle_frame.h toggleCarry); a new look asks for the frame that draws it.
void applyLook(App& a, PrAppWindow* window, ToggleLook look) {
#if NEXUS_MACOS
    (void)a;
    prAppWindowSetOpacity(window, static_cast<float>(look.alpha));
    scaleWindow(window, look.scale);
#else
    const ToggleCarry carry = toggleCarry(a.motion.phase(), look, a.motion.animates());
    prAppWindowSetOpacity(window, static_cast<float>(carry.windowOpacity));
    if (a.view.toggleLook == carry.frame) return;
    a.view.toggleLook = carry.frame;
    if (prAppWindowIsVisible(window)) prAppWindowRequestFrame(window);
#endif
}

// Does what the overlay's rules answered. Show covers the screen with the window, shows it and gives it the keyboard
// (prAppWindowFocus shows a hidden window first, and gives an overlay the keyboard without activating nexus), then
// checks after kKeyCheckSeconds that it has the keyboard. Hide hides it and, on macOS, gives the keyboard back to the
// app the person was in when the overlay showed, if the overlay held the keyboard and the hide is no `handOff` to the
// browser (overlay.h overlayReturnsFocus, platform.h returnOverlayFocus).
// `hotkey`: the act is the person's system hotkey. On every desktop its show zooms and fades in from nexus's own frame,
// and its hide zooms and fades out, the window passing clicks and hidden to the rules until it is off the screen
// (toggle_motion.h; Glenn, 2026-12-04: "get it back, and lock that in. we don't lose that." and "we need to get this
// working on the other platforms too... =p"). Every other show and hide is at once.
void carryOut(App& a, OverlayAct act, bool handOff = false, bool hotkey = false) {
    if (act == OverlayAct::None || a.window == nullptr)
        return;
    PrAppWindow* window = prStudioWindowAppWindow(a.window);
    PrApp* app = prStudioWindowApp(a.window);
#if !NEXUS_MACOS
    // Windows and Linux draw the zoom and fade in nexus's frame, which only a backdrop that presents alpha shows as a
    // fade to what is behind (toggle_frame.h); over any other the hotkey's toggle is at once, as every other.
    if (hotkey && a.shownBackdrop != PrAppWindowBackdrop_Transparent) {
        hotkey = false;
        if (!std::exchange(a.toggleAtOnceSaid, true))
            std::fprintf(stderr, "nexus: the overlay's window shows no transparent backdrop (overlay_blur is on, or the "
                "desktop gives the window none), so the hotkey shows and hides it at once, without its zoom and fade\n");
    }
#endif
    // Whether the person sees it as shown: a window fading out after the hotkey's hide is hidden already.
    const bool shown = prAppWindowIsVisible(window) && !a.motion.hiding();
    // Check idle before any reveal or sign-in claim. macOS authenticates while the overlay stays hidden.
    if (a.lock && act != OverlayAct::Hide) a.lock->tick(lockNow());
#ifdef __APPLE__
    if ((act == OverlayAct::Hide) == shown) prioritizeOverlayTransition(a.view.windowApp.surface.flags.foreground_priority);
#endif
    if (act == OverlayAct::Hide) {
        a.host.secrets.closeVault();
        PrSurface focusSurface{};
        if (prAppWindowSurface(window, &focusSurface) == PrStatus_Ok)
            protectOverlayFocus(focusSurface, false, false);
        a.preparingReveal = false;
        if (a.board) a.board->cancelPreparation();
        a.boardRevealStep.reset();
        a.view.accountPicker.reset();
        prAppTimerCancel(app, kKeyCheckTag);
        if (shown) a.play(a.view.windowApp.surface.closeChirp);
        // Read before the hide, which takes the keyboard from the window.
        const bool hadKeyboard = shown && prAppWindowIsActive(window);
        // The hotkey's hide of the window nexus's frame is on zooms and fades out on screen, ended by a frame
        // (beginFrame); every other hide, and one over a hide still fading, takes it off the screen now.
        const bool fades = a.motion.hide(hotkey, prAppWindowIsVisible(window), lockNow(), toggleTiming(a));
        if (fades) {
            prAppWindowSetPointerPassthrough(window, true);
            prAppWindowRequestFrame(window);
        } else {
            prAppWindowSetVisible(window, false);
            prAppWindowSetPointerPassthrough(window, false);
            scaleWindow(window, 1);
        }
#if NEXUS_MACOS || defined(_WIN32)
        if (prAppWindowSurface(window, &focusSurface) == PrStatus_Ok)
            returnOverlayFocus(focusSurface, overlayReturnsFocus(hadKeyboard, handOff));
#else
        (void)hadKeyboard;
        (void)handOff;
#endif
        return;
    }
#if NEXUS_MACOS
    // LocalAuthentication presents its own UI. Keep the overlay hidden until the current attempt succeeds.
    if (a.lock && !a.lock->requestReveal(lockNow())) return;
#endif
    PrSurface surface{};
#if NEXUS_MACOS || defined(_WIN32)
    if (prAppWindowSurface(window, &surface) == PrStatus_Ok) rememberOverlayFocusOwner(surface);
#endif
#if defined(__linux__)
    // A Wayland client does not size its own surface. Where the compositor has wlr-layer-shell, Prax makes the overlay a
    // layer surface over the whole output, panels included, and ignores the state; elsewhere (GNOME) the overlay covers
    // its screen as a fullscreen window (platform.h).
    prAppWindowSetState(window, PrAppWindowState_Fullscreen);
#endif
    const ToggleShow step = a.motion.show(hotkey, prAppWindowIsVisible(window), lockNow(), toggleTiming(a));
    if (step == ToggleShow::Reverse) {
        // Still on screen, fading out after the hotkey's hide: it takes clicks again and zooms back in from where it is
        // (or, for a show not the hotkey's, is whole at once); the keyboard is given below.
        prAppWindowSetPointerPassthrough(window, false);
        applyLook(a, window, a.motion.look());
        if (a.motion.moving()) prAppWindowRequestFrame(window);
        a.play(a.view.windowApp.surface.openChirp);     // hidden to the person until now: a show, as a reveal's
    } else if (prAppWindowSurface(window, &surface) != PrStatus_Ok || !coverScreen(surface)) {
        std::fprintf(stderr, "nexus: the overlay could not be given the whole screen (no native view, window or "
            "screen), so it covers the screen's work area only, inside the menu bar or the taskbar\n");
    }
    if (step == ToggleShow::Veil) {
        if (!a.view.lockScreen && a.board && a.model->tab_count() && a.model->tab(a.model->active()).kind == TabKind::Dashboard)
            a.board->prepare({});
        a.preparingReveal = true;
        a.revealFrameReady = false;
        a.boardRevealStep.reset();
        applyLook(a, window, a.motion.look());     // alpha 0 until nexus's own frame is drawn (trace)
        prAppWindowSetVisible(window, true);
        prAppWindowRequestUnpacedFrame(window);
        // A locked window claims no sign-in: the browser opens only for an owner who has unlocked (window_lock.h).
        if (!a.lock || a.lock->drawsContent()) a.host.signIn.shown();
        return;
    }
    if (!a.preparingReveal) {
        prAppWindowFocus(window);
        prAppTimerSet(app, kKeyCheckTag, kKeyCheckSeconds, 0);
    }
}

// A window fading out after the hotkey's hide (toggle_motion.h) is hidden, to the rules and to the person.
bool overlayVisible(const App& a) {
    return a.window != nullptr && prAppWindowIsVisible(prStudioWindowAppWindow(a.window)) && !a.motion.hiding();
}

bool overlayActive(const App& a) {
    return a.window != nullptr && prAppWindowIsActive(prStudioWindowAppWindow(a.window)) && !a.motion.hiding();
}

void requestFrame(App& a) {
    if (a.window != nullptr) prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
}

// What posts a notice for the window's thread, from any thread: into the inbox, then a wake (appEvent takes it).
LockPost lockPoster(App& a) {
    return [inbox = a.lockInbox](LockNotice notice) {
        inbox->mail.post(std::move(notice));
        if (PrApp* app = inbox->app.load()) prAppWake(app);
    };
}

// A normal window (--windowed) that locks: its content leaves the screen at once (opacity 0, which the window server
// applies now, before a sleep), and comes back only with the lock screen's frame (trace), so that no old frame stays in
// a capture, the Dock's thumbnail or Mission Control.
void veil(App& a) {
    if (a.window == nullptr) return;
    PrAppWindow* window = prStudioWindowAppWindow(a.window);
    prAppWindowSetOpacity(window, 0);
    a.preparingReveal = true;
    a.revealFrameReady = false;
    a.boardRevealStep.reset();
    prAppWindowRequestUnpacedFrame(window);
}

// The window, for the lock (window_lock.h).
WindowLock::Hooks lockHooks(App& a, bool overlay) {
    WindowLock::Hooks h;
    h.overlay = overlay;
    h.visible = [&a] { return overlayVisible(a); };
    h.hide = [&a] { carryOut(a, OverlayAct::Hide); };
    h.reveal = [&a] { carryOut(a, a.rules.hotkey(overlayVisible(a), overlayActive(a))); };
    h.veil = [&a] { veil(a); };
    h.screen = [&a](std::optional<View::LockScreen> screen) { a.view.lockScreen = std::move(screen); };
    h.signInLock = [&a] { a.host.signIn.lock(); };
    h.signInShown = [&a] { a.host.signIn.shown(); };
    h.frame = [&a] { requestFrame(a); };
    h.surface = [&a] {
        PrSurface surface{};
        if (a.window == nullptr || prAppWindowSurface(prStudioWindowAppWindow(a.window), &surface) != PrStatus_Ok)
            surface = PrSurface{};
        return surface;
    };
    h.post = lockPoster(a);
    h.log = [](const std::string& line) { std::fprintf(stderr, "nexus: %s\n", line.c_str()); };
    return h;
}

// The clipboard's text for the prompt (View::paste), on the app's thread: a Paste event through the host, which cuts it
// to the room the prompt has left, and otherwise to the focused control as Prax delivers its own paste.
void pasted(void* context, PrStatus status, PrStringView text) {
    App& a = appOf(context);
    if (status != PrStatus_Ok || text.size == 0 || a.host.ui == nullptr) {
        return;
    }
    PrAppEvent e{};
    e.kind = PrAppEventKind_Paste;
    e.input.text = text;
    if (!a.host.event(e)) {
        prUiPushEvent(a.host.ui, kPrUiViewportMain, &e);
    }
    if (a.window != nullptr) {
        prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
    }
}

// Attachments (frame_host.h FrameHost::beginAttachment): each pasted image, clipboard file, file chosen with the plus
// and file dropped on the window is listed above the prompt at once, loading, and its bytes are read, converted and
// checked off the frame thread (loadAttachment). What runs here, on the app's thread, is only what must: asking the
// system, and the one copy out of a buffer that is valid only during its callback.

// A file's bytes read from its path, off the frame thread: exactly `size` bytes, or why not.
AttachmentLoad readPath(std::string path, std::uint64_t size, std::string failed) {
    return [path = std::move(path), size, failed = std::move(failed)](std::string* error) {
        std::string bytes;
        if (size > kMaxAttachmentBytes) {
            *error = failed + " Attachments support 32 MiB per file.";
            return bytes;
        }
        std::ifstream input(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
        bytes.resize(size);
        if (!input || !input.read(bytes.data(), std::streamsize(bytes.size())) || input.peek() != EOF) {
            *error = failed + " Check that it is still there and readable, and paste it again.";
            bytes.clear();
        }
        return bytes;
    };
}

// The bytes of a file already read (a platform without paths), checked off the frame thread.
AttachmentLoad heldBytes(std::string bytes) {
    return [held = std::make_shared<std::string>(std::move(bytes))](std::string*) { return std::move(*held); };
}

// A clipboard image's pixels made a PNG, off the frame thread.
AttachmentLoad encodePng(std::vector<uint8_t> pixels, size_t stride, PrUVec2 extent, std::string failed) {
    return [held = std::make_shared<std::vector<uint8_t>>(std::move(pixels)), stride, extent,
            failed = std::move(failed)](std::string* error) {
        std::string png;
        std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> codecs(
            prCompressCodecSetCreateDefault(), prCompressCodecSetDestroy);
        const PrPixelView view{held->data(), stride, extent};
        const size_t size = codecs ? prPngEncode(view, 0, codecs.get(), nullptr, 0) : 0;
        if (size == 0 || size > kMaxAttachmentBytes) {
            *error = failed;
            return png;
        }
        png.resize(size);
        prPngEncode(view, 0, codecs.get(), reinterpret_cast<uint8_t*>(png.data()), size);
        return png;
    };
}

// A clipboard PNG's bytes, as the system holds them (a screenshot), checked off the frame thread: no decode, no encode.
AttachmentLoad checkPng(std::string bytes, std::string failed) {
    return [held = std::make_shared<std::string>(std::move(bytes)), failed = std::move(failed)](std::string* error) {
        static constexpr char kSignature[] = "\x89PNG\r\n\x1a\n";
        if (held->size() < 8 || held->compare(0, 8, kSignature, 8) != 0) {
            *error = failed;
            return std::string();
        }
        return std::move(*held);
    };
}

// The files of a source (the clipboard, a drop), each an attachment. A source other than the
// clipboard is retained until its last read ends.
struct FileRead {
    App& app;
    PrAppDataSource source;
    struct File { std::uint64_t id; std::string name; uint32_t index; uint64_t size; };
    std::vector<File> files;    // read through the system, for a platform that gives no path
    size_t next = 0;
    ~FileRead() {
        if (source != kPrAppDataSourceClipboard && app.window) prAppDataRelease(prStudioWindowApp(app.window), source);
    }
    void redraw() const { if (app.window) prAppWindowRequestFrame(prStudioWindowAppWindow(app.window)); }
};

void readNextFile(std::unique_ptr<FileRead> request);
void fileBytes(void* context, PrStatus status, PrByteView bytes) {
    std::unique_ptr<FileRead> request(static_cast<FileRead*>(context));
    const auto& file = request->files[request->next];
    auto& words = request->app.view.windowApp.surface.words;
    if (status != PrStatus_Ok || bytes.size != file.size)
        request->app.host.failAttachment(file.id, uiFormat(words.clipboard_file_failed, {{"file", file.name}}));
    else
        request->app.host.loadAttachment(file.id, heldBytes(std::string(reinterpret_cast<const char*>(bytes.data), bytes.size)));
    request->redraw();
    ++request->next;
    readNextFile(std::move(request));
}

void readNextFile(std::unique_ptr<FileRead> request) {
    if (request->next >= request->files.size() || !request->app.window) return;
    const auto& file = request->files[request->next];
    auto* raw = request.release();
    prAppDataReadFile(prStudioWindowApp(raw->app.window), raw->source, file.index, 0, file.size, fileBytes, raw);
}

void filesRead(void* ctx, PrStatus read, const PrAppDataFile* files, uint32_t count) {
    std::unique_ptr<FileRead> r(static_cast<FileRead*>(ctx));
    auto& words = r->app.view.windowApp.surface.words;
    if (read != PrStatus_Ok || !count) {
        r->app.view.problem = words.clipboard_empty;
        r->redraw();
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const std::string name(files[i].name.data, files[i].name.size);
        const bool refused = files[i].directory || files[i].size > kMaxAttachmentBytes;
        // Its reservation in the 128 MiB budget is its size (nothing for one refused for its size).
        const auto id = r->app.host.beginAttachment(name, refused ? 0 : std::size_t(files[i].size));
        if (id == 0) continue;
        if (refused)
            r->app.host.failAttachment(id, words.clipboard_size);
        else if (files[i].path.size)
            r->app.host.loadAttachment(id, readPath(std::string(files[i].path.data, files[i].path.size), files[i].size,
                uiFormat(words.clipboard_file_failed, {{"file", name}})));
        else
            r->files.push_back({id, name, i, files[i].size});
    }
    r->redraw();
    readNextFile(std::move(r));
}

// Reads the files of `source` into attachments; a source other than the clipboard is retained for the reads.
void attachFilesOf(App& a, PrAppDataSource source) {
    if (!a.window || source == kPrAppDataSourceNone) return;
    if (source != kPrAppDataSourceClipboard) prAppDataRetain(prStudioWindowApp(a.window), source);
    prAppDataReadFiles(prStudioWindowApp(a.window), source, filesRead, new FileRead{a, source, {}});
}

// A clipboard image: its PNG as the system holds it when there is one, else its pixels encoded. The attachment is
// listed before either read.
struct ImageRead {
    App& app;
    std::uint64_t id;
};

void imagePixels(void* ctx, PrStatus read, PrPixelView pixels) {
    std::unique_ptr<ImageRead> r(static_cast<ImageRead*>(ctx));
    const auto& failed = r->app.view.windowApp.surface.words.clipboard_image_failed;
    if (read != PrStatus_Ok || pixels.extent.x == 0 || pixels.extent.y == 0 ||
            uint64_t(pixels.extent.x) * pixels.extent.y > 32 * 1024 * 1024) {
        r->app.host.failAttachment(r->id, failed);
    } else {
        // The pixels are valid only during this call: copied, tightly, then encoded off the frame thread.
        const size_t row = size_t(pixels.extent.x) * 4;
        std::vector<uint8_t> copy(row * pixels.extent.y);
        for (uint32_t y = 0; y < pixels.extent.y; ++y)
            std::memcpy(copy.data() + y * row, pixels.data + y * pixels.stride, row);
        r->app.host.loadAttachment(r->id, encodePng(std::move(copy), row, pixels.extent, failed));
    }
    if (r->app.window) prAppWindowRequestFrame(prStudioWindowAppWindow(r->app.window));
}

void imagePng(void* ctx, PrStatus read, PrByteView bytes) {
    std::unique_ptr<ImageRead> r(static_cast<ImageRead*>(ctx));
    if (read == PrStatus_Ok && bytes.size != 0) {
        if (bytes.size > kMaxAttachmentBytes)
            r->app.host.failAttachment(r->id, r->app.view.windowApp.surface.words.clipboard_image_failed);
        else
            r->app.host.loadAttachment(r->id, checkPng(std::string(reinterpret_cast<const char*>(bytes.data), bytes.size),
                r->app.view.windowApp.surface.words.clipboard_image_failed));
        if (r->app.window) prAppWindowRequestFrame(prStudioWindowAppWindow(r->app.window));
        return;
    }
    // No PNG on the clipboard: the system decodes the image to pixels (on the app's thread, inside Prax: a gap
    // recorded for Prax), which are encoded off it.
    if (!r->app.window) return;
    auto* raw = r.release();
    prAppDataReadImage(prStudioWindowApp(raw->app.window), kPrAppDataSourceClipboard, imagePixels, raw);
}

// One Command-V (paste_read.h PasteJoin): the clipboard's forms and its text are asked for together on the press, and
// the paste is decided by what it holds, whichever answer comes first. Text goes to the composer that asked, if it still
// has the focus in the same tab.
struct PasteRead {
    App& app;
    size_t tab;
    PasteJoin join;
};

void pasteStep(const std::shared_ptr<PasteRead>& r, PasteJoin::Step step) {
    App& a = r->app;
    if (!a.window || step == PasteJoin::Step::Wait || step == PasteJoin::Step::Nothing) return;
    auto* app = prStudioWindowApp(a.window);
    switch (step) {
        case PasteJoin::Step::Failed:
            a.view.problem = a.view.windowApp.surface.words.clipboard_failed;
            prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
            break;
        case PasteJoin::Step::Files:
            attachFilesOf(a, kPrAppDataSourceClipboard);
            break;
        case PasteJoin::Step::Image: {
            const auto id = a.host.beginAttachment("pasted-image.png");
            if (id != 0)
                prAppDataReadCustom(app, kPrAppDataSourceClipboard, {"public.png", 10}, imagePng, new ImageRead{a, id});
            prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
            break;
        }
        case PasteJoin::Step::Text: {
            const auto& text = r->join.pasteText();
            if (a.model->tab_count() && a.model->tab(a.model->active()).id == r->tab &&
                    a.view.prompt != kPrLayoutNodeNone && prUiFocus(a.host.ui) == a.view.prompt)
                pasted(&a, PrStatus_Ok, {text.data(), text.size()});
            break;
        }
        default:
            break;
    }
}

void clipboardForms(void* context, PrStatus status, PrAppDataFormFlags forms) {
    std::unique_ptr<std::shared_ptr<PasteRead>> r(static_cast<std::shared_ptr<PasteRead>*>(context));
    pasteStep(*r, (*r)->join.formsRead(status == PrStatus_Ok, forms & PrAppDataFormFlag_Files,
        forms & PrAppDataFormFlag_Image, forms & PrAppDataFormFlag_Text));
}

void clipboardText(void* context, PrStatus status, PrStringView text) {
    std::unique_ptr<std::shared_ptr<PasteRead>> r(static_cast<std::shared_ptr<PasteRead>*>(context));
    pasteStep(*r, (*r)->join.textRead(status == PrStatus_Ok, {text.data, text.size}));
}

// Command-V: both reads start on the press.
void readClipboard(App& a) {
    if (!a.window) return;
    auto* app = prStudioWindowApp(a.window);
    auto r = std::make_shared<PasteRead>(PasteRead{a, a.model->tab_count() ? a.model->tab(a.model->active()).id : 0, {}});
    prAppDataReadForms(app, kPrAppDataSourceClipboard, clipboardForms, new std::shared_ptr<PasteRead>(r));
    prAppDataReadText(app, kPrAppDataSourceClipboard, clipboardText, new std::shared_ptr<PasteRead>(r));
}

// The window's kit theme (view.h). Over the overlay's Transparent backdrop the window draws no background of its own,
// so the see-through fill is the window part's (view.cpp, style::kOverlayOpacity), which the window clears to.
bool open(void* context, PrStudioWindow* window) {
    App& a = appOf(context);
    a.window = window;
    a.opened = true;
#ifdef __APPLE__
    PrSurface surface{};
    if (prAppWindowSurface(prStudioWindowAppWindow(window), &surface) == PrStatus_Ok)
        trackForegroundPriority(surface, a.overlay ? a.view.hide : std::function<void()>{}, a.view.windowApp.surface.flags.foreground_priority);
#elif defined(_WIN32)
    // As on macOS, another program coming to the front hides the overlay, whether or not it had the keyboard yet. The
    // hook only notes it; the next frame hides (beginFrame), outside the message the hook was read in.
    PrSurface otherSurface{};
    if (a.overlay && prAppWindowSurface(prStudioWindowAppWindow(window), &otherSurface) == PrStatus_Ok)
        watchOtherPrograms(otherSurface, [&a] {
            a.otherProgramActive = true;
            requestFrame(a);
        });
#endif
#if NEXUS_MACOS || defined(_WIN32) || defined(__linux__)
    // The OS's app switcher (Command-Tab; Alt-Tab, Win-Tab; Alt-Tab, Super-Tab) hides the overlay at once, on the switch.
    // Noted here; the next frame asks the rules (beginFrame).
    PrSurface switchSurface{};
    if (a.overlay && prAppWindowSurface(prStudioWindowAppWindow(window), &switchSurface) == PrStatus_Ok)
        watchAppSwitcher(switchSurface, [&a] {
            a.appSwitched = true;
            requestFrame(a);
        });
#endif
#if NEXUS_MACOS
    // A launcher the client policy lists (hide_when_apps_open, stock Quicksilver) opening over the overlay hides it as the
    // app switcher does: noted here, carried out by the next frame (beginFrame), the same hide as the hotkey's.
    PrSurface launcherSurface{};
    if (a.overlay && prAppWindowSurface(prStudioWindowAppWindow(window), &launcherSurface) == PrStatus_Ok)
        watchLaunchers(launcherSurface, [&a] { return a.view.windowApp.surface.hideWhenAppsOpen; }, [&a] {
            a.appSwitched = true;
            requestFrame(a);
        });
#endif
#if NEXUS_MACOS
    // AppKit never gives the view Command-Escape (key_forward.h): taken ahead of it, and pressed in the next round.
    PrSurface keySurface{};
    if (prAppWindowSurface(prStudioWindowAppWindow(window), &keySurface) == PrStatus_Ok &&
            keySurface.kind == PrSurfaceKind_NsView)
        a.keyForward = forwardCommandEscape(keySurface.handle, [&a](unsigned held) {
            auto modifiers = PrAppModifierFlags(style::kCommand);
            if (held & kForwardShift) modifiers |= PrAppModifierFlag_Shift;
            if (held & kForwardControl) modifiers |= PrAppModifierFlag_Control;
            if (held & kForwardAlt) modifiers |= PrAppModifierFlag_Alt;
            a.view.forwardedChords.emplace_back(PrAppKey_Escape, modifiers);
            if (a.window) prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
        });
    // Command-H is hide mode's key, never the app's Hide (key_forward.h releaseHideKey).
    releaseHideKey();
#endif
    const auto power = prAppPower(prStudioWindowApp(window));
    a.view.savingPower = power.lowPower || power.source == PrAppPowerSource_Battery;
    PrKitTheme theme = windowTheme(a.fonts, a.overlay);
    prKitSetTheme(prStudioWindowKit(window), &theme);
    // The faces of the window's text fonts made in the Studio app's shaper now, before the first frame (font_prefetch.h):
    // made on the first frame, they were most of its work.
    a.view.windowShaper = prStudioWindowShaper(window);
    warmShaper(a.view.windowShaper, a.fonts, a.overlay);
    a.terminals = std::make_unique<PraxTerminals>(prStudioWindowKit(window), a.fonts, prStudioWindowApp(window),
        prStudioWindowAppWindow(window));
    a.terminals->keepShellReady = kShellHost == ShellHost::Posix;
    a.terminals->machines = a.machines;
    a.view.terminals = a.terminals.get();
    // The terminal tabs kept from the last launch, each a new shell in its directory; a tab whose shell cannot start
    // closes, as one opened with Command-T does.
    for (const auto& [id, dir] : a.reopen) {
        if (a.terminals->openIn(id, dir))
            continue;
        for (std::size_t i = 0; i < a.model->tab_count(); ++i) {
            if (a.model->tab(i).id == id) {
                a.model->close_tab(i);
                break;
            }
        }
    }
    a.reopen.clear();
    // A link the system could not open (no browser): the window shows again, as openExternal hid it to give the
    // browser the screen. The card carries no status text (view.cpp accountPanel, the owner's rule); setup says when a
    // desktop has no default browser (server/setup.h browser).
    a.urls = std::make_unique<UrlOpener>(systemBrowser(prStudioWindowApp(window), [&a] {
        a.browserMissing = true;
        if (PrApp* app = a.wakeApp.load()) prAppWake(app);
    }));
    PraxBoard::Desc board;
    board.kit = prStudioWindowKit(window);
    board.fonts = a.fonts;
    board.app = prStudioWindowApp(window);
    board.window = prStudioWindowAppWindow(window);
    std::string clientDir, why;
    if (clientHome(&clientDir, &why)) board.storageDirectory = clientDir + "/dashboard-storage";
    board.initialExtent = {1000, 780};
    PrAppDisplayInfo screen{};
    if (a.overlay && prAppDisplays(board.app, &screen, 1))
        board.initialExtent = {float(screen.extent.x), float(screen.extent.y)};
    board.initialExtent.y -= a.look.tabs.height * a.look.ui.scale(a.look.textSteps) + 1;
    // A page's link that arrives while the window is locked is not opened (window_lock.h openUnlessLocked).
    const auto lockedNow = [&a] { return a.lock && !a.lock->drawsContent(); };
    const auto logLine = [](const std::string& line) { std::fprintf(stderr, "nexus: %s\n", line.c_str()); };
    const auto openExternal = [&a](const std::string& url) {
        // A requested browser/sign-in handoff deliberately releases focus before launching another app; a link the
        // opener drops (not http or https, url_opener.h webLink) hides nothing.
        if (a.overlay && webLink(url)) carryOut(a, OverlayAct::Hide, true);
        a.urls->open(url);
    };
    board.open = openUnlessLocked(openExternal, lockedNow, logLine);
    if (a.overlay)
        board.visible = [&a] { return overlayVisible(a); };
    a.board = std::make_unique<PraxBoard>(board);
    a.view.board = a.board.get();
    a.host.terminals = a.terminals.get();
    a.host.board = a.board.get();
    a.host.ui = prStudioWindowUi(window);
    // Command-V in the prompt: the clipboard's text comes back through the host, which cuts it to the prompt's room.
    // The copy writes the clipboard only: its sound is the view's, once, on the press (view.cpp copyFrom; it played
    // here too, and every copy sounded twice).
    a.view.copy = [&a](const std::string& text) {
        return a.window && prAppDataWriteText(prStudioWindowApp(a.window), kPrAppDataSourceClipboard,
            {text.data(), text.size()}) == PrStatus_Ok;
    };
    // Files dropped on the window: attachments above the prompt.
    a.view.dropFiles = [&a](PrAppDataSource source) { attachFilesOf(a, source); };
    a.view.paste = [&a] { readClipboard(a); };
    // In-app sign-in's URL, in the default browser off the frame thread (frame_host.h LinkSignIn, url_opener.h); a URL
    // the system cannot open is the flow's to end at its deadline, and is never printed. A window that is not an overlay
    // shows from the start, so it may claim now.
    a.view.openLink = openUnlessLocked(openExternal, lockedNow, logLine);
    // The new window plays from a restart's hand-over on (restart.h).
    a.sounds.attach(a.view, [&a] { return a.host.soundScope(); },
                    [&a] { return a.restart && a.restart->phase() != RestartPhase::Idle; });
    a.host.signIn.openUrl = openExternal;
#if NEXUS_LINK
    a.host.signIn.forwardPage = [](const std::string& host, std::uint16_t port, bool codex, std::function<void()> wake) {
        return forwardSignInPage(host, port, codex, std::move(wake));
    };
#elif NEXUS_LIVE_LINK && defined(_WIN32)
    // A remote server's private sign-in page through WSL2, as the link and an upload reach it (command.h
    // signInForwardCommand): ssh there forwards the page's port, and WSL2 hands it to Windows' loopback for the browser.
    a.host.signIn.forwardPage = [&a](const std::string& host, std::uint16_t port, bool codex, std::function<void()> wake) {
        return forwardSignInPage(host, port, codex, std::move(wake), a.host.wsl);
    };
#endif
    // Return or a click on the lock screen asks the system again.
    a.view.unlock = [&a] { if (a.lock) a.lock->ask(); };
    if (!a.overlay && (!a.lock || a.lock->drawsContent())) {
        a.host.signIn.shown();
    }
    setBudget(a, prStudioWindowApp(window));
    a.wakeApp = prStudioWindowApp(window);
#if defined(__APPLE__)
    a.reload.start([&a] { if (auto* app = a.wakeApp.load()) prAppWake(app); });
#endif
    prAppWake(prStudioWindowApp(window));   // a link that changed before the window opened
    // A window that is not an overlay shows from the start: it asks the owner now.
    if (!a.overlay) {
        a.lockInbox->app = prStudioWindowApp(window);
        if (a.lock) a.lock->ask();
    }
    // A restarted normal window stands where the old one stood, then tells it that it is up (client_restart.h).
    if (!a.overlay && a.restartFrom.restarting()) {
        auto* appWindow = prStudioWindowAppWindow(window);
        if (a.restored && a.restored->havePosition) {
            if (a.restored->width && a.restored->height)
                prAppWindowSetExtent(appWindow, PrUVec2{a.restored->width, a.restored->height});
            const PrAppDisplayPosition place{PrAppDisplayId(a.restored->display), PrVec2{a.restored->x, a.restored->y}};
            prAppWindowSetPosition(appWindow, &place);
        }
        a.restartFrom.ready();
        a.restartFrom.close();
    }
    return true;
}

// The terminals and the board end with the window, while its kit still exists. An overlay window that Prax closes
// before it opened could not draw (its swap chain): the run stops with it, as its last window, and fails.
void closeWindow(void* context, PrStudioWindow*, PrStatus) {
    App& a = appOf(context);
    if (a.overlay && overlayCloseFailed(a.opened, a.stopping)) {
        std::fprintf(stderr, "nexus: the overlay window could not open (Prax could not make its swap chain)\n");
        a.failed = true;
    }
    // The directories as they are now, not as last read (terminals.h reads one a frame, each once a second).
    if (a.terminals != nullptr) {
        a.terminals->readDirectories();
    }
    a.host.keepTerminals();
    a.host.keepComposers();     // the last keys typed before a quit
#if defined(__APPLE__)
    a.reload.stop();
#endif
    a.wakeApp = nullptr;
    a.window = nullptr;
    a.view.paste = nullptr;
    a.view.dropFiles = nullptr;
    a.view.openLink = nullptr;
    a.host.signIn.lost();
    a.host.signIn.openUrl = nullptr;
    a.host.ui = nullptr;
    a.host.board = nullptr;
    a.host.terminals = nullptr;
    a.view.board = nullptr;
    a.board.reset();
    a.urls.reset();
    a.view.terminals = nullptr;
    a.terminals.reset();
}

// The kit's own palette, the one open() and the text scale's keys set: the window gives the kit Studio's theme again
// whenever the palette this returns differs from the kit's (studio_window.cpp renderFrame 404-412), which would put
// Studio's type sizes back over the window's scaled ones.
void palette(void*, PrStudioWindow* window, const PrAppUserPreferences*, PrKitPalette* out) {
    *out = prStudioWindowKit(window)->theme.palette;
}

void beginFrame(void* context, PrStudioWindow* window, const PrAppFrame* f) {
    App& a = appOf(context);
    updateLocalCalendar(a.view.calendar);
    a.shownBackdrop = f->backdrop;  // what the toggle's zoom and fade is drawn over on Windows and Linux (carryOut)
#ifdef __APPLE__
    PrSurface prioritySurface{};
    if (prAppWindowSurface(prStudioWindowAppWindow(window), &prioritySurface) == PrStatus_Ok) {
        updateForegroundPriority(prioritySurface, a.view.windowApp.surface.flags.foreground_priority);
        a.view.headerNotch = displayNotch(prioritySurface);
    }
#endif
    // The frame's work starts here, after the swap chain's wait; it ends in trace(), once the frame is rendered.
    a.hitch.begin();
    // The idle check before the frame is built, so that a frame after the timeout is the lock screen's. The lock screen
    // says it in the profile's words (ui_text lock_*), which change nothing else about the lock.
    if (a.lock) {
        a.lock->setWords(a.view.windowApp.surface.words);
        a.lock->tick(lockNow());
    }
#if defined(__linux__)
    // Linux's switcher signal: the compositor took the keyboard while Alt or Super was held (Alt-Tab, Super-Tab).
    if (a.overlay && a.switchOnLoss.frame(overlayVisible(a), overlayActive(a), SwitcherOs::Linux)) a.appSwitched = true;
#endif
    if (a.appSwitched) {
        a.appSwitched = false;
        // The switch hides the overlay as the hotkey's hide does, and gives no keyboard back: the switcher gives it to
        // the app the person picks (a hand-off, overlay.h overlayReturnsFocus).
        if (a.overlay) carryOut(a, a.rules.switchedAway(overlayVisible(a)), true);
    }
#if defined(_WIN32)
    if (a.otherProgramActive) {
        a.otherProgramActive = false;
        // Not while the reveal is still drawn see-through, as macOS skips an overlay at alpha 0; the key check after
        // the show hides one that did not get the keyboard.
        if (a.overlay && a.view.hide && !a.preparingReveal) a.view.hide();
    }
#endif
#if defined(__APPLE__)
    if (const auto* next = a.reload.current(); next != a.module) {
        a.module = next;
        prUiForget(prStudioWindowKit(window)->ui, &a.look);
        a.view.tabWidths.clear();
        a.view.items.clear();
        std::fprintf(stderr, "nexus: applied native client module %.12s\n", next->revision);
    }
    if (a.module) {
        a.module->begin(a.host, prStudioWindowKit(window), a.fonts, f->time, f->display);
    } else
#endif
    {
        a.host.beginFrame(prStudioWindowKit(window), a.fonts, f->time, f->display);
    }
    if (a.preparingReveal) {
        // A locked window shows the lock screen alone: it waits for no page.
        const bool sprint = !a.view.lockScreen && a.board && a.model->tab_count() &&
            a.model->tab(a.model->active()).kind == TabKind::Dashboard;
        a.revealFrameReady = !sprint || (a.boardRevealStep && a.board->readyToReveal(*a.boardRevealStep));
        return;
    }
    // The hotkey's zoom and fade, one step a frame; a hide's last frame takes the window off the screen, at alpha 0, so
    // nothing of it stays after (toggle_motion.h).
    if (a.overlay && a.motion.moving()) {
        PrAppWindow* moving = prStudioWindowAppWindow(window);
        const ToggleMotion::Frame step = a.motion.frame(lockNow());
        applyLook(a, moving, step.look);
        if (step.orderOut) {
            prAppWindowSetVisible(moving, false);
            prAppWindowSetPointerPassthrough(moving, false);
            scaleWindow(moving, 1);
        }
    }
    if (a.overlay && !a.motion.hiding()) {
        PrSurface focusSurface{};
        if (prAppWindowSurface(prStudioWindowAppWindow(window), &focusSurface) == PrStatus_Ok)
            protectOverlayFocus(focusSurface, a.view.windowApp.surface.flags.protect_overlay_focus, a.rules.keyed());
    }
    // A change of the window's visibility or keyboard asks for a frame, so each one is seen here. An overlay that loses
    // the keyboard to another app hides; this is not a setting (Glenn, 2026-12-02: "i would settle for just hide").
    if (a.overlay)
        carryOut(a, a.rules.observe(overlayVisible(a), overlayActive(a)));
}

// The overlay at launch: creates its window, registers the hotkey, and leaves the overlay hidden.
// nexus creates the window here rather than through the app's description because a Studio window's open comes with
// its first frame and a hidden window has no frames (Prax 2908525 studio_window.h prStudioWindowCreate, app_window.h
// prAppWindowSetVisible): waiting on open() for a.window, nothing ever showed the overlay (models/Overlay.tla held,
// witnesses/WOverlayHeldAfterOpen).
bool start(void* context, PrStudioApp* studio) {
    App& a = appOf(context);
    updateLocalCalendar(a.view.calendar);
    prAppTimerSet(prStudioAppApp(studio), kClockTickTag, 1, 1);
    // The client lock: the events Prax does not report (client_lock_platform.h), and its idle check every few seconds,
    // which runs while the overlay is hidden too.
    if (a.lock) {
        a.lockInbox->app = prStudioAppApp(studio);
        a.lockEvents = watchLockEvents(lockPoster(a));
        prAppTimerSet(prStudioAppApp(studio), kLockTickTag, kLockTickSeconds, kLockTickSeconds);
        // A normal window reads the policy's idle timeout too (appEvent).
        if (!a.overlay) {
            a.hotkeyGeneration = a.view.application->refresh();
            prAppTimerSet(prStudioAppApp(studio), kPolicyCheckTag, 1, 1);
        }
    }
    if (!a.overlay)
        return true;
    PrStatus created = prStudioWindowCreate(studio, a.overlayWindow, &a.window);
    if (created != PrStatus_Ok) {
        std::fprintf(stderr, "nexus: the overlay window could not be created (status %d)\n", int(created));
        return false;
    }
    // Sized to the screen now, while hidden, so that the first show (carryOut) finds the window at the size it shows at
    // and its first frame makes the swap chain once, at that size, rather than once and again after a resize.
#if defined(__linux__)
    prAppWindowSetState(prStudioWindowAppWindow(a.window), PrAppWindowState_Fullscreen);
#endif
    PrSurface surface{};
    if (prAppWindowSurface(prStudioWindowAppWindow(a.window), &surface) == PrStatus_Ok) {
#if NEXUS_MACOS
        prepareOverlayPanel(surface);
#endif
        coverScreen(surface);
    }
    a.hotkeyGeneration = a.view.application->refresh();
    std::string why;
    a.registeredHotkey = overlayBinding(*a.view.application, why);
    if (!why.empty()) std::fprintf(stderr, "nexus: %s\n", why.c_str());
    PrStatus status = prAppHotkeyRegister(prStudioAppApp(studio), a.registeredHotkey, kHotkeyTag);
    prAppTimerSet(prStudioAppApp(studio), kPolicyCheckTag, 1, 1);
#if defined(__linux__)
    // No Wayland client holds a key globally: the desktop's own shortcut runs `nexus --toggle`, and the window listens
    // for it (overlay_toggle.h). Listening is what a registered hotkey is elsewhere, so launch shows nothing. Beside it,
    // the GlobalShortcuts portal where the desktop has one and setup does not bind the key (hotkey_portal.h).
    if (status == PrStatus_NotSupported && !a.home.empty()) {
        std::string toggleWhy;
        PrApp* wake = prStudioAppApp(studio);
        a.toggle = OverlayToggle::start(overlayTogglePath(a.home), [wake] { prAppWake(wake); }, &toggleWhy);
        if (a.toggle) status = PrStatus_Ok;
        else std::fprintf(stderr, "nexus: %s\n", toggleWhy.c_str());
        if (portalHotkeyWanted(std::getenv("XDG_CURRENT_DESKTOP")))
            a.portalHotkey = PortalHotkey::start([wake] { prAppWake(wake); });
    }
#endif
    if (status != PrStatus_Ok) {
        char line[512];
        std::snprintf(line, sizeof line, "nexus: the overlay hotkey (key code %u) did not register (status %d: %s), so "
            "only launching nexus shows the overlay; another app may hold the key: edit overlay_hotkey in the client profile",
            unsigned(a.registeredHotkey.code), int(status),
            status == PrStatus_NotAllowed ? "another app or the system holds it" : "no global hotkeys");
        std::fprintf(stderr, "%s\n", line);
        // The one launch failure the person must be told: on Windows nexus has no terminal, so a message box says it.
        showLaunchError(line);
    } else {
        a.play(a.view.windowApp.surface.startupChirp);
    }
    // Launch shows nothing and takes no focus (the owner 2026-11-10: "I want nothing visible no change, no input focus
    // change ... until the hotkey"); the link connects meanwhile. Only with no hotkey does launch show it, else never.
    // A restart is the exception: the overlay shows again if it showed, once the old window has ended.
    if (a.restartFrom.restarting()) {
        a.restartFrom.ready();
        if (a.restored && a.restored->overlayVisible && status == PrStatus_Ok) {
            a.restartShowUntil = lockNow() + kRestartShowSeconds;
            prAppTimerSet(prStudioAppApp(studio), kRestartShowTag, kRestartPollSeconds, kRestartPollSeconds);
        } else {
            a.restartFrom.close();
        }
    }
    if (status != PrStatus_Ok)
        carryOut(a, a.rules.hotkey(overlayVisible(a), overlayActive(a)));
    return true;
}

// The run stops: the windows close after this, which is no failure of theirs.
void shutdown(void* context, PrStudioApp*) {
    App& a = appOf(context);
    a.frameTrace.flush();
    a.stopping = true;
    // The pictures loading off the frame thread realize in the app's texture cache, which goes with the run.
    a.view.pictureLoads.finish();
    // A prompt still up goes, and nothing wakes the app once it has stopped.
    if (a.lock) a.lock->cancel();
    a.lockEvents.reset();
    a.lockInbox->app = nullptr;
#if defined(__linux__)
    a.toggle.reset();   // its thread wakes the app, which has stopped
    a.portalHotkey.reset();
#endif
}

// The app's events: the hotkey, and the key check after a show.
void appEvent(void* context, PrStudioApp* studio, const PrAppEvent* e) {
    App& a = appOf(context);
    HitchScope scope(&a.hitch, Phase::Input);
    if (e->kind == PrAppEventKind_Timer && e->tag == kClockTickTag && updateLocalCalendar(a.view.calendar)) {
        if (a.window && prAppWindowIsVisible(prStudioWindowAppWindow(a.window)))
            prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
        return;
    }
    if (e->kind == PrAppEventKind_PowerChanged) {
        const auto power = prAppPower(prStudioAppApp(studio));
        a.view.savingPower = power.lowPower || power.source == PrAppPowerSource_Battery;
        if (a.window && overlayVisible(a)) prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
    }
    if (e->kind == PrAppEventKind_DisplaysChanged && a.window != nullptr)
        setBudget(a, prStudioWindowApp(a.window));
    // The client lock: the notices other threads posted (answers, events), Prax's sleep and screen lock, the idle check.
    if (a.lock) {
        if (e->kind == PrAppEventKind_Wake)
            a.lock->notices(a.lockInbox->mail.take(), lockNow());
        else if (const LockReason why = relockFor(*e); why != LockReason::None)
            a.lock->relock(why);
        else if (e->kind == PrAppEventKind_Timer && e->tag == kLockTickTag)
            a.lock->tick(lockNow());
    }
    if (e->kind == PrAppEventKind_Wake) a.host.pollBackground();
    if (e->kind == PrAppEventKind_Wake && a.browserMissing.exchange(false)) {
        // Through the rules, as the hotkey: a Show they did not answer would keep the keyboard noted from before the
        // hand-off, and the next frame (Wayland gives the keyboard after the map) would hide it as a blur.
        if (a.overlay && !(overlayVisible(a) && overlayActive(a)))
            carryOut(a, a.rules.hotkey(overlayVisible(a), overlayActive(a)));
        requestFrame(a);
    }
#if defined(__linux__)
    // `nexus --toggle` (overlay_toggle.h): each request is a press of the hotkey.
    if (e->kind == PrAppEventKind_Wake && a.overlay && (a.toggle || a.portalHotkey)) {
        const unsigned presses = (a.toggle ? a.toggle->take() : 0) + (a.portalHotkey ? a.portalHotkey->take() : 0);
        for (unsigned n = presses; n > 0; --n)
            carryOut(a, a.preparingReveal ? OverlayAct::Hide : a.rules.hotkey(overlayVisible(a), overlayActive(a)), false,
                true);
    }
#endif
#if NEXUS_MACOS || defined(_WIN32) || defined(__linux__)
    // A click on a notification (platform.h): that AI's tab, shown.
    if (e->kind == PrAppEventKind_Wake) {
        for (const std::uint64_t session : takeNotificationClicks()) {
            a.host.showSession(session);
            if (a.overlay && !(overlayVisible(a) && overlayActive(a))) carryOut(a, OverlayAct::Show);
            else if (!a.overlay && a.window) prAppWindowFocus(prStudioWindowAppWindow(a.window));
            requestFrame(a);
        }
    }
#endif
    if (e->kind == PrAppEventKind_Timer && e->tag == kRestartTag) {
        if (a.restart) a.restart->tick(lockNow());
        if (!a.restart || a.restart->phase() == RestartPhase::Idle) prAppTimerCancel(prStudioAppApp(studio), kRestartTag);
        return;
    }
    if (e->kind == PrAppEventKind_Timer && e->tag == kRestartShowTag) {
        if (!a.restartFrom.parentGone() && lockNow() < a.restartShowUntil) return;
        prAppTimerCancel(prStudioAppApp(studio), kRestartShowTag);
        a.restartFrom.close();
        if (!overlayVisible(a)) carryOut(a, a.rules.hotkey(false, false));
        return;
    }
    if (!a.overlay) {
        // A normal window has no hotkey; the policy's idle timeout is all it reads.
        if (a.lock && e->kind == PrAppEventKind_Timer && e->tag == kPolicyCheckTag) {
            const auto generation = a.view.application->refresh();
            if (generation == a.hotkeyGeneration) return;
            a.hotkeyGeneration = generation;
            std::string why;
            a.lock->setIdleSeconds(lockIdleSeconds(*a.view.application, why));
            if (!why.empty()) std::fprintf(stderr, "nexus: %s\n", why.c_str());
        }
        return;
    }
    if (e->kind == PrAppEventKind_Hotkey && e->tag == kHotkeyTag) {
        // The person's hotkey: its show and hide zoom and fade (carryOut), starting in this event.
        carryOut(a, a.preparingReveal ? OverlayAct::Hide : a.rules.hotkey(overlayVisible(a), overlayActive(a)), false,
            true);
    } else if (e->kind == PrAppEventKind_Timer && e->tag == kPolicyCheckTag) {
        const auto generation = a.view.application->refresh();
        if (generation == a.hotkeyGeneration) return;
        a.hotkeyGeneration = generation;
        std::string why;
        if (a.lock) {
            a.lock->setIdleSeconds(lockIdleSeconds(*a.view.application, why));
            if (!why.empty()) std::fprintf(stderr, "nexus: %s\n", why.c_str());
            why.clear();
        }
        const auto next = overlayBinding(*a.view.application, why);
        auto* app = prStudioAppApp(studio);
        if (why.empty() && (next.code != a.registeredHotkey.code || next.modifiers != a.registeredHotkey.modifiers)) {
            if (prAppHotkeyRegister(app, next, kHotkeyTag) == PrStatus_Ok) a.registeredHotkey = next;
            else {
                prAppHotkeyRegister(app, a.registeredHotkey, kHotkeyTag);
                why = "The overlay shortcut is unavailable. Choose another overlay_hotkey in the client profile.";
            }
        }
        if (!why.empty()) std::fprintf(stderr, "nexus: %s\n", why.c_str());
        if (a.window) prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
    } else if (e->kind == PrAppEventKind_Timer && e->tag == kKeyCheckTag) {
        OverlayAct act = a.rules.keyCheck(overlayVisible(a), overlayActive(a));
        if (act == OverlayAct::Hide)
            std::fprintf(stderr, "nexus: the overlay did not get the keyboard within %.1f s of showing, so it is "
                "hidden rather than cover other apps without it; press the hotkey again\n", kKeyCheckSeconds);
        carryOut(a, act);
    }
}

// While the sprint tab shows, its page takes the events it is routed (sprint.h routeBoardEvent); the rest go to the
// window's tree.
bool event(void* context, PrStudioWindow*, const PrAppEvent* e) {
    auto& a = appOf(context);
    // The person's input starts the lock's idle time again while unlocked; input that comes after the timeout locks first,
    // and then reaches only the lock screen (FrameHost::event).
    if (a.lock) a.lock->input(*e, lockNow());
#if defined(__linux__)
    // The modifiers the compositor last sent, for the switcher signal at the loss of the keyboard (overlay.h
    // SwitchOnLoss): Alt-Tab and Super-Tab, whose Tab the compositor keeps.
    // A modifier's own press carries the modifiers from before it (the compositor sends the new ones after the key), so
    // Alt's and Super's own presses and releases count by their key.
    if (e->kind == PrAppEventKind_KeyDown || e->kind == PrAppEventKind_KeyUp || e->kind == PrAppEventKind_PointerDown ||
            e->kind == PrAppEventKind_PointerUp || e->kind == PrAppEventKind_PointerMove) {
        HeldKeys held;
        held.alt = (e->modifiers & PrAppModifierFlag_Alt) != 0;
        held.super = (e->modifiers & PrAppModifierFlag_Super) != 0;
        const bool key = e->kind == PrAppEventKind_KeyDown || e->kind == PrAppEventKind_KeyUp;
        const bool down = e->kind == PrAppEventKind_KeyDown;
        if (key && e->keyboard.key == PrAppKey_Alt) held.alt = down;
        if (key && e->keyboard.key == PrAppKey_Meta) held.super = down;
        a.switchOnLoss.keys(held);
    }
#endif
    // Alt+F4 (Windows' close, WM_CLOSE) on the overlay hides it, as Command-Q does on macOS (platform_mac.mm): nexus keeps
    // running and the hotkey shows it again. Taken, so Prax does not close the window, which ended nexus. A normal
    // window's close is left to Prax, as macOS's Quit is.
    if (e->kind == PrAppEventKind_CloseRequested && a.overlay && !a.stopping) {
        if (a.view.hide) a.view.hide();
        return true;
    }
    if (e->kind == PrAppEventKind_KeyDown || e->kind == PrAppEventKind_Text ||
            e->kind == PrAppEventKind_PointerDown) a.view.lastInput = e->time;
#if defined(__APPLE__)
    if (a.module) return a.module->event(a.host, *e);
#endif
    return a.host.event(*e);
}

void build(void* context, PrStudioWindow* window, PrLayoutNode root, PrVec2 extent) {
    App& a = appOf(context);
    a.view.extent = extent;
#if defined(__APPLE__)
    if (a.module) {
        a.module->build(a.view, prStudioWindowKit(window), root);
        return;
    }
#endif
    a.host.build(prStudioWindowKit(window), root);
}

bool laidOut(void* context, PrStudioWindow* window) {
    App& a = appOf(context);
    if (a.motion.moving()) return true;     // a frame for each step of the toggle's zoom and fade
    if (a.bench == 0) {
#if defined(__APPLE__)
        if (a.module) return a.module->wantsFrame(a.view);
#endif
        return windowWantsFrame(a.view);
    }
    if (a.stats.frames >= a.bench) {
        prAppStop(prStudioWindowApp(window));
        return false;
    }
    return true;
}

// The frame's end: Prax's own phases (studio_window.cpp renderFrame) into the hitch detector, which ends the frame.
// Prax's wait (the swap chain's) is not work; the rounds are the layout, the scene and its play the draw, and the
// render the present.
void trace(void* context, const PrStudioWindowFrameTimes* t) {
    App& a = appOf(context);
    if (a.view.windowApp.surface.flags.performance_recording)
        a.frameTrace.record(prTimeSystemToUnixMilliseconds(prTimeSystemNow()), prTimeMonotonicMilliseconds(),
            {t->total, t->wait, t->build, t->scene, t->play, t->render, t->gap, t->inputWait, t->extent.x, t->extent.y});
    if (a.preparingReveal) {
        auto* window = prStudioWindowAppWindow(a.window);
        if (a.revealFrameReady && t->extent.x > 0 && t->extent.y > 0) {
            // Studio submitted the updated frame. Complete it before exposing the surface.
            if (a.view.lockScreen)
                prGpuDeviceWaitIdle(prStudioAppDevice(prStudioWindowStudioApp(a.window)));
            a.preparingReveal = false;
            if (!a.overlay) {
                // A normal window veiled by a relock (veil): the lock screen's frame is drawn, so it shows again,
                // without taking the keyboard or asking; Return or a click asks.
                prAppWindowSetOpacity(window, 1);
            } else {
                // The completed frame must be visible before AppKit is asked to give the panel the keyboard. The
                // hotkey's show starts its zoom and fade here, from this frame, already part of the way in
                // (toggle_motion.h revealed); any other show is whole at once.
                applyLook(a, window, a.motion.revealed(lockNow()));
                if (a.motion.moving()) prAppWindowRequestFrame(window);
                prAppWindowFocus(window);
                a.play(a.view.windowApp.surface.openChirp);
                prAppTimerSet(prStudioWindowApp(a.window), kKeyCheckTag, kKeyCheckSeconds, 0);
                // Platforms that authenticate over a visible window ask here. macOS is already unlocked.
                if (a.lock) a.lock->shown();
            }
        } else {
            if (a.board && !a.boardRevealStep) a.boardRevealStep = a.board->postedStep();
            prAppWindowRequestFrame(window);
        }
    }
    HitchDetector& hitch = a.hitch;
    if (hitch.inFrame()) {
        hitch.add(Phase::Layout, t->build);
        hitch.add(Phase::Draw, t->scene + t->play);
        hitch.add(Phase::Present, t->render);
        hitch.end();
    }
    FrameStats& s = appOf(context).stats;
    double work = t->total - t->wait;
    ++s.frames;
    s.total += t->total;
    s.work += work;
    s.worstTotal = std::max(s.worstTotal, t->total);
    s.worstWork = std::max(s.worstWork, work);
}

void printStats(const FrameStats& s) {
    if (s.frames == 0)
        return;
    std::printf("nexus: %u frames; work (rounds, layout, scene, render) %.2f ms average, %.2f ms worst; "
        "with the swap chain wait %.2f ms average, %.2f ms worst\n", s.frames, s.work / s.frames, s.worstWork,
        s.total / s.frames, s.worstTotal);
}

// The offscreen frame: the same tree, laid out and painted without a window (offscreen.h). ---------------------------

// Lays the window out at `extent` px for a display of `ratio`, renders it into a pixel buffer, and writes a PNG.
int screenshot(App& a, const char* path, PrVec2 extent, float ratio) {
    // With --backdrop the window is drawn as the overlay draws it, see-through; otherwise opaque, since an offscreen
    // frame has nothing behind it to show through.
    OffscreenFrame off(a.view, a.fonts, extent, ratio, a.backdrop);
    auto terminals = std::make_unique<PraxTerminals>(off.kit(), a.fonts, nullptr, nullptr);
    a.view.terminals = terminals.get();
    PraxBoard::Desc boardDesc;
    boardDesc.kit = off.kit();
    boardDesc.fonts = a.fonts;
    auto board = std::make_unique<PraxBoard>(boardDesc);
    a.view.board = board.get();
    auto frame = [&] {
        // A screenshot waits for the page's thread, so that it shows the page as of this frame.
        off.frame([&](double time, const PrAppDisplay& display) {
            board->frame(time, display);
            board->wait();
        }, [&] { board->wait(); });
    };
    if (a.model->tab_count() != 0 && a.model->tab(a.model->active()).kind == TabKind::Dashboard) {
        // The dashboard's page at the address the server gave, once it has loaded and painted its first answers,
        // within 20 s; or the line that says why it has none.
        const std::string& name = a.model->tab(a.model->active()).name;
        const std::string url = a.host.dashboardUrl(name);
        if (!a.statePages) {
            std::fprintf(stderr, "nexus: a screenshot of a state file loads no dashboard's page\n");
        } else if (url.empty()) {
            std::fprintf(stderr, "nexus: the server gave no address for the dashboard \"%s\"\n", name.c_str());
        } else {
            board->offer(url);
            for (int i = 0; i < 1000 && !board->settled(); ++i) {
                frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (!board->settled())
                std::fprintf(stderr, "nexus: the dashboard \"%s\" did not settle: %s\n", name.c_str(),
                    board->problem().c_str());
        }
    }
    if (a.demoTerminal) {
        // A terminal tab running /bin/sh in the home directory, after a command has printed, within 10 s.
        terminals->program = "/bin/sh";
        const std::size_t id = a.model->add_terminal();
        if (!terminals->open(id))
            a.model->close_tab(a.model->active());
        const char* command = "echo nexus terminal tab; uname -sm\r";
        bool typed = false;
        for (int i = 0; i < 500 && terminals->text(id).find("Darwin") == std::string::npos; ++i) {
            frame();
            // Once the shell has started (on the terminals' thread) and drawn its prompt.
            if (!typed && i >= 10 && terminals->text(id).find_first_not_of(" \n") != std::string::npos) {
                PrAppEvent e{};
                e.kind = PrAppEventKind_Text;
                e.input.text = PrStringView{command, std::strlen(command)};
                prUiPushEvent(off.ui(), kPrUiViewportMain, &e);
                typed = true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    // Enough frames for every query to read a layout: the first round routes nothing, and scrolling reads the last one.
    for (int i = 0; i < 4; ++i)
        frame();
    // --session-menu: one click on the selected AI's tab, as the window feeds it the pointer: the menu of its sessions
    // open under it.
    bool menuFailed = false;
    PrLayoutTree* shotTree = prUiTree(off.ui());
    if (a.sessionMenuShot && (a.view.menuAnchor == kPrLayoutNodeNone ||
            !prLayoutNodeIsValid(shotTree, a.view.menuAnchor))) {
        std::fprintf(stderr, "nexus: --session-menu needs an AI's tab in front\n");
        menuFailed = true;
    } else if (a.sessionMenuShot) {
        PrLayoutTree* tree = shotTree;
        const PrRect tab = prLayoutRectToPx(prLayoutNodeBounds(tree, a.view.menuAnchor, PrLayoutCoordinates_Viewport));
        PrAppEvent click{};
        click.pointer.position = PrVec2{(tab.left + tab.right) / 2, (tab.top + tab.bottom) / 2};
        click.pointer.clicks = 1;
        click.pointer.primary = true;
        for (const PrAppEventKind kind : {PrAppEventKind{PrAppEventKind_PointerDown}, PrAppEventKind{PrAppEventKind_PointerUp}}) {
            click.kind = kind;
            routeSessionMenu(a.view, off.ui(), click);
        }
        if (!a.view.sessionMenu.gesture.open()) {
            std::fprintf(stderr, "nexus: --session-menu: the AI in front has fewer than two live sessions\n");
            menuFailed = true;
        }
        for (int i = 0; i < 4; ++i)
            frame();
    }
    // --archive-ask: Command-W's modal over the AI's tab (window.star _modals archive_session), as Command-W opens it
    // on the session the tab shows.
    if (a.archiveShot) {
        const std::uint64_t shown = a.view.shownSession ? a.view.shownSession() : 0;
        if (shown == 0) {
            std::fprintf(stderr, "nexus: --archive-ask needs an AI's tab in front that shows a session\n");
            menuFailed = true;
        } else {
            if (!openModalCard(a.view, "archive_session", shown)) {
                std::fprintf(stderr, "nexus: --archive-ask: the policy declares no archive_session modal\n");
                menuFailed = true;
            }
            for (int i = 0; i < 4; ++i)
                frame();
        }
    }
    const int code = menuFailed ? 2 : off.write(path, a.backdrop) ? 0 : 1;
    a.view.board = nullptr;
    board.reset();
    a.view.terminals = nullptr;
    terminals.reset();
    return code;
}

// Writes the main display's size in logical px and its pixel ratio, from a headless Prax app that never runs (so it
// shows nothing). Returns false if there is no display.
bool mainDisplay(float* width, float* height, float* ratio) {
    PrAppOptions options = prAppOptionsDefault();
    options.headless = true;
    PrApp* app = prAppCreate(PrAppBackend_Default, &options);
    if (app == nullptr)
        return false;
    PrAppDisplayInfo info{};
    const bool found = prAppDisplays(app, &info, 1) != 0;   // the main display first
    prAppDestroy(app);
    if (!found)
        return false;
    *width = info.extent.x;
    *height = info.extent.y;
    *ratio = info.display.pixelRatio;
    return true;
}

// Sample entries for --demo: every kind, and a person's message long enough to wrap.
void seedDemo(Model& model, std::size_t tab) {
    model.append(0, Entry{EntryKind::Person,
        "I'd like the transcript to keep up with a long conversation, so here is a message long enough to wrap onto a "
        "second line and show how a bubble grows when it runs past most of the column."});
    model.append(0, Entry{EntryKind::AI,
        "Sure. The bubble is laid out by Prax, so it wraps at the column's width and keeps its corners however many "
        "lines it takes."});
    model.append(0, Entry{EntryKind::Notice, "read 3 files"});
    model.append(0, Entry{EntryKind::AI, "Anything else before I start?"});
    model.set_draft(tab, "Can you look at why the nightly build went red?");
    model.send(tab);
    model.set_draft(tab, "After that, review the open PR");
    model.queue(tab);
}

} // namespace

int nexusClientMain(int argc, char** argv) {
    // No core file holds a secret typed into the dialog (no_core.h).
    if (!nexus::noCoreDumps()) {
        std::fprintf(stderr, "nexus: core dumps could not be turned off: %s\n", std::strerror(errno));
    }
    const char* shot = nullptr;
    std::size_t tab = 1;
    bool tabGiven = false;
    bool demo = false;
    const char* demoImage = nullptr;    // --demo-image FILE.png: a person's message holding it
    std::vector<const char*> demoImageAlone;    // --demo-image-alone FILE.png: a person's message holding only it
    std::vector<const char*> demoPending;       // --demo-pending FILE: an attachment waiting above the prompt
    const char* demoHeld = nullptr;             // --demo-held TEXT: a held (queued) message
    bool demoTerminal = false;
    bool backdrop = false;
    bool windowed = false;
    bool printConfig = false;
    unsigned bench = 0;
    const char* server = nullptr;
    const char* serverCommand = nullptr;
    const char* state = nullptr;
    bool lost = false;
    bool hideShot = false;
    bool lockedShot = false;
    bool helpShot = false;          // --help-sheet: the screenshot shows the help sheet open (help_sheet.h)
    bool askShot = false;           // --ask-code: the screenshot shows the sign-in code's ask card (view.cpp askCard)
    bool sessionMenuShot = false;   // --session-menu: the screenshot shows the menu of the AI's sessions open
    bool archiveShot = false;       // --archive-ask: the screenshot shows Command-W's question
    float helpScroll = 0;           // --help-scroll PX: scrolled that far down
    float shotWidth = 0, shotHeight = 0;    // --size WxH: the screenshot's size in points
    bool usage = false;
    const std::vector<std::string> launchArgs(argv + 1, argv + argc);   // a restart's new window takes them again
#if defined(__linux__)
    // `nexus --toggle`: what the desktop's shortcut runs (overlay_toggle.h). It asks the running window and shows
    // nothing itself.
    if (argc == 2 && std::strcmp(argv[1], "--toggle") == 0) {
        std::string toggleHome, toggleWhy;
        if (!clientHome(&toggleHome, &toggleWhy) || !requestOverlayToggle(overlayTogglePath(toggleHome), &toggleWhy)) {
            std::fprintf(stderr, "nexus: %s\n", toggleWhy.c_str());
            return 1;
        }
        return 0;
    }
#endif
    for (int i = 1; i < argc && !usage; ++i) {
        if (std::strcmp(argv[i], "--server") == 0 && i + 1 < argc) {
            server = argv[++i];
        } else if (std::strcmp(argv[i], "--server-command") == 0 && i + 1 < argc) {
            serverCommand = argv[++i];
        } else if (std::strcmp(argv[i], "--state") == 0 && i + 1 < argc) {
            state = argv[++i];
        } else if (std::strcmp(argv[i], "--lost") == 0) {
            lost = true;
        } else if (std::strcmp(argv[i], "--hide-mode") == 0) {
            hideShot = true;
        } else if (std::strcmp(argv[i], "--locked") == 0) {
            lockedShot = true;
        } else if (std::strcmp(argv[i], "--ask-code") == 0) {
            askShot = true;
        } else if (std::strcmp(argv[i], "--session-menu") == 0) {
            sessionMenuShot = true;
        } else if (std::strcmp(argv[i], "--archive-ask") == 0) {
            archiveShot = true;
        } else if (std::strcmp(argv[i], "--help-sheet") == 0) {
            helpShot = true;
        } else if (std::strcmp(argv[i], "--help-scroll") == 0 && i + 1 < argc) {
            helpScroll = std::strtof(argv[++i], nullptr);
        } else if (std::strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            char* end = nullptr;
            shotWidth = std::strtof(argv[++i], &end);
            shotHeight = end != nullptr && *end == 'x' ? std::strtof(end + 1, nullptr) : 0;
            usage = usage || shotWidth < 200 || shotHeight < 200 || shotWidth > 8000 || shotHeight > 8000;
        } else if (std::strcmp(argv[i], "--windowed") == 0) {
            windowed = true;
        } else if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            shot = argv[++i];
        } else if (std::strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            tab = std::size_t(std::strtoul(argv[++i], nullptr, 10));
            tabGiven = true;
        } else if (std::strcmp(argv[i], "--bench") == 0 && i + 1 < argc) {
            bench = unsigned(std::strtoul(argv[++i], nullptr, 10));
        } else if (std::strcmp(argv[i], "--demo-image") == 0 && i + 1 < argc) {
            demoImage = argv[++i];
        } else if (std::strcmp(argv[i], "--demo-image-alone") == 0 && i + 1 < argc) {
            demoImageAlone.push_back(argv[++i]);
        } else if (std::strcmp(argv[i], "--demo-pending") == 0 && i + 1 < argc) {
            demoPending.push_back(argv[++i]);
        } else if (std::strcmp(argv[i], "--demo-held") == 0 && i + 1 < argc) {
            demoHeld = argv[++i];
        } else if (std::strcmp(argv[i], "--demo") == 0) {
            demo = true;
        } else if (std::strcmp(argv[i], "--demo-terminal") == 0) {
            demoTerminal = true;
        } else if (std::strcmp(argv[i], "--backdrop") == 0) {
            backdrop = true;
        } else if (std::strcmp(argv[i], "--print-window-config") == 0) {
            printConfig = true;
        } else {
            usage = true;
        }
    }
    // The window's home, ~/.nexus/client (client_home.h), made mode 0700 if missing. On Windows the window has no
    // terminal: its error lines go to nexus.log there (src/platform.h). Then its config, whose problems are logged
    // (clientConfig also says when there is no home to read it from). A screenshot of a state file reads neither.
    std::string home;
    // A window the old one started for /restart (client_restart.h) waits for the old one's lock rather than exiting as a
    // second window does. The variable leaves the environment either way, so no child of this window sees it.
    RestartParent restartFrom;
    const bool restarted = restartFrom.take() && state == nullptr && !usage && !shot && !printConfig;
    if (state == nullptr) {
        std::string homeWhy;
        const bool haveHome = clientHome(&home, &homeWhy);
        const bool madeHome = haveHome && makeClientHome(home, &homeWhy);
        if (!usage && !shot && !printConfig) {
            bool claimed = madeHome && claimClientHome(home, &homeWhy);
            for (int i = 0; restarted && madeHome && !claimed && homeWhy.empty() && i < int(kRestartLockSeconds * 20); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                claimed = claimClientHome(home, &homeWhy);
            }
            if (restarted && !claimed && homeWhy.empty())
                homeWhy = "the window being restarted did not let the client home go";
            if (!claimed) {
                if (homeWhy.empty()) return 0;
                std::fprintf(stderr, "nexus: %s\n", homeWhy.c_str());
                return 1;
            }
        }
        startErrorLog(madeHome ? home : std::string());
        if (haveHome && !madeHome) {
            std::fprintf(stderr, "nexus: %s\n", homeWhy.c_str());
        }
        // No dialog for it: launch shows nothing but a hotkey that failed (AGENTS.md). With no home, Windows has no
        // log.
        clientConfig();
    }
    if (usage) {
        std::fprintf(stderr, "usage: nexus [--windowed] [--tab N] [--demo] [--demo-terminal] [--demo-image FILE.png] [--demo-image-alone FILE.png] "
            "[--demo-pending FILE] [--demo-held TEXT] [--screenshot PATH.png "
            "[--backdrop] [--locked] [--size WxH] [--state FILE [--lost] [--hide-mode] [--help-sheet [--help-scroll PX]] [--ask-code] [--session-menu] [--archive-ask]]] [--bench FRAMES] [--print-window-config] [--server HOST]\n"
            "             [--server-command WORDS]\n");
        return 2;
    }
    if ((demoImage != nullptr || !demoImageAlone.empty() || !demoPending.empty() || demoHeld != nullptr) && shot == nullptr) {
        std::fprintf(stderr, "nexus: --demo-image, --demo-image-alone, --demo-pending and --demo-held are only supported "
            "with --screenshot\n");
        return 2;
    }
    if (lockedShot && shot == nullptr) {
        std::fprintf(stderr, "nexus: --locked is only supported with --screenshot\n");
        return 2;
    }
    // Screenshot fixtures draw a state file or the demo, never the person's live window.
    if (shot != nullptr && state == nullptr && !demo && !demoTerminal) {
        std::fprintf(stderr, "nexus: --screenshot draws a state file (--state) or the demo (--demo, --demo-terminal) "
            "only, never the live window\n");
        return 2;
    }
    if ((state != nullptr && (shot == nullptr || server != nullptr)) ||
            ((lost || hideShot || helpShot || askShot) && state == nullptr) || ((shotWidth > 0) && shot == nullptr)) {
        std::fprintf(stderr, "nexus: --state draws a screenshot only, without --server; --lost and --hide-mode need "
            "--state\n");
        return 2;
    }
#if !NEXUS_LIVE_LINK
    if (state != nullptr) {
        std::fprintf(stderr, "nexus: this build has no --state (it was configured with -DNEXUS_LINK=OFF)\n");
        return 2;
    }
#endif
#if NEXUS_LIVE_LINK
    // No server named, by --server or a `server` line in the config: the server on this machine, reached with no ssh
    // (docs/setup.md; below).
    bool localServer = false;
    if (server == nullptr && state == nullptr && shot == nullptr && !demo && !demoTerminal && !bench && !printConfig) {
        server = clientConfig().serverHost.c_str();
        localServer = !clientConfig().serverSet;
    }
#endif
    if (server != nullptr) {
#if NEXUS_LIVE_LINK
        if (shot != nullptr || demo || demoTerminal || bench != 0 || printConfig) {
            std::fprintf(stderr, "nexus: --server runs the live window only, without --screenshot, --demo, "
                "--demo-terminal, --bench or --print-window-config\n");
            return 2;
        }
#else
        std::fprintf(stderr, "nexus: this build has no --server (it was configured with -DNEXUS_LINK=OFF)\n");
        return 2;
#endif
    }

    if (printConfig) {
        policy::Host policy("client");
        if (!home.empty()) policy.watch(home + "/policy.bundle.json");
        WindowApplication description;
        description.update(policy, "dashboard", {}, false, false, 0, 0);
        std::string why;
        const auto hotkey = overlayBinding(policy, why);
        if (!why.empty()) std::fprintf(stderr, "nexus: %s\n", why.c_str());
        std::string name;
        for (const PrAppModifierFlags modifier : {PrAppModifierFlags(PrAppModifierFlag_Shift),
                 PrAppModifierFlags(PrAppModifierFlag_Control), PrAppModifierFlags(PrAppModifierFlag_Alt),
                 PrAppModifierFlags(PrAppModifierFlag_Super)}) {
            if (!(hotkey.modifiers & modifier)) continue;
            const auto label = prAppModifierName(modifier);
            name += modifier == style::kCommand ? style::kCommandName : std::string(label.data, label.size);
            name += '-';
        }
        const auto code = prAppKeyCodeName(hotkey.code);
        name += hotkey.code == PrAppKeyCode_Backquote ? "backtick" : std::string(code.data, code.size);
        std::printf("nexus: the overlay window, as nexus asks Prax for it\n"
            "role: Overlay (a borderless panel above other apps, on every Space and beside fullscreen apps)\n"
            "backdrop: %s; opens hidden; shown by the hotkey\n"
            "presence: %s\n"
            "hotkey: %s (PrAppKeyCode %u, modifiers 0x%x)\n"
            "frame: the whole screen with the pointer, menu bar or taskbar included, set through the native window at "
            "each show\n"
            "default background alpha: %.2f; tab strip fill alpha: %.2f\n",
            description.surface.flags.overlay_blur ? "Blur" : "Transparent", description.surface.flags.overlay_accessory ? "Accessory" : "Regular",
            name.c_str(), unsigned(hotkey.code), unsigned(hotkey.modifiers),
            double(description.overlayOpacity), double(description.surface.tabs.opacity));
        return 0;
    }

    // The AIs are the server's (AGENTS.md "AI tabs"): none until its state arrives over the link, or, for a
    // screenshot of a state file, the file's (sync/client.h aisOf).
    const bool fromState = state != nullptr;
#if NEXUS_LIVE_LINK
    sync::Sessions held;
    if (fromState) {
        std::ifstream in(state, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "nexus: could not read %s\n", state);
            return 2;
        }
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string why;
        if (!sync::readStateFile(bytes, &held, &why)) {
            std::fprintf(stderr, "nexus: %s: %s\n", state, why.c_str());
            return 2;
        }
    }
#endif
    // The fleet's machines, by which a terminal tab in ssh is named. A screenshot runs no ssh.
    MachineList machines;
    if (shot == nullptr) {
        machines = loadMachines();
        if (!machines.calm.empty())
            std::printf("nexus: %s\n", machines.calm.c_str());
        else if (machines.error.empty())
            std::printf("nexus: %zu machines from nova-config\n", machines.machines.size());
        else
            std::fprintf(stderr, "nexus: %s\n", machines.error.c_str());
    }
    // The order the person last left the AI tabs in (tab_order.h), which the server's AIs take as they arrive.
    // The stores of what the window keeps across launches are each a file in its home, which a screenshot of a state
    // file never reads. They are read here, before the window shows, and written by the writer's thread, so that no
    // frame waits on the disk; the writer makes every waiting write before nexus exits.
    static StoreWriter writer;
    static TabOrderStore order;
    static TabOrderStore terminalStore;
    static TabOrderStore selection;
    static TabOrderStore scale;
    static TabOrderStore hideStore;
    static KeptDraftsStore keptDrafts;
    static ComposerStore composerStore;
    std::vector<std::string> savedOrder;
    sync::KeptDrafts kept;
    bool keptReadable = false;
    std::map<std::string, Composer> composers;
    bool composersReadable = false;
    if (!fromState) {
        order = writer.wrap(fileTabOrderStore());
        terminalStore = writer.wrap(fileTerminalsStore());
        selection = writer.wrap(fileSelectedTabStore());
        scale = writer.wrap(fileTextScaleStore());
        hideStore = writer.wrap(fileHideModeStore());
        keptDrafts = writer.wrap(fileKeptDraftsStore());
        composerStore = writer.wrap(fileComposerStore());
        std::string orderWarning;
        savedOrder = loadTabOrderNames(order, &orderWarning);
        if (!orderWarning.empty())
            std::fprintf(stderr, "nexus: %s\n", orderWarning.c_str());
        // The drafts kept for this window's server only: a draft goes back to an AI of that name on that server.
        if (server != nullptr && keptServer(server)) {
            std::string keptWarning;
            kept = loadKeptDrafts(keptDrafts, server, &keptReadable, &keptWarning);
            if (!keptWarning.empty())
                std::fprintf(stderr, "nexus: %s\n", keptWarning.c_str());
            // Every AI tab's held message and draft as the last window on this server left them (tab_order.h
            // ComposerKeeper), given back as each AI's tab arrives.
            std::string composerWarning;
            composers = loadComposers(composerStore, server, &composersReadable, &composerWarning);
            if (!composerWarning.empty())
                std::fprintf(stderr, "nexus: %s\n", composerWarning.c_str());
        } else if (server != nullptr) {
            std::fprintf(stderr, "nexus: the server \"%s\" holds a space or a control character, so the drafts of "
                "AIs taken off it are kept in this window only, until it quits\n", loggable(server).c_str());
        }
    }
    // What the window being restarted showed (client_restart.h): its drafts are given back with the kept ones (once
    // each), and the file goes once read.
    std::optional<RestartState> restored;
    if (restarted && !home.empty()) {
        const std::string path = home + "/" + kRestartStateFile;
        std::string text, why;
        RestartState saved;
        if (fileTabOrderStore(path).read(&text, &why) && parseRestartState(text, &saved, &why)) {
            carryRestartDrafts(&kept, saved.drafts);
            restored = std::move(saved);
        } else if (!why.empty()) {
            std::fprintf(stderr, "nexus: %s could not be restored (%s)\n", path.c_str(), why.c_str());
        }
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
    }
    // No dashboards and no AIs yet: both are the server's (sync/dashboards.h, sync/client.h), and arrive with its
    // state; a screenshot of a state file has the file's dashboards from the start.
    static Model model({});
#if NEXUS_LIVE_LINK
    if (fromState) {
        std::vector<std::string> dashboards;
        for (const sync::Dashboard& d : held.dashboards()) dashboards.push_back(d.name);
        model.sync_dashboards(dashboards);
        sync::AIStrip{}.take(model, held);
        if (!tabGiven) tab = model.active() + 1;
    }
#endif
    const bool live = shot == nullptr;
    TabOrderStore layoutStore;
    SavedLayout savedLayout;
    bool haveLayout = false;
    bool layoutReadable = true;
    if (live) {
        layoutStore = writer.wrap(fileLayoutStore());
        std::string text, error;
        if (layoutStore.read(&text, &error)) {
            haveLayout = parseLayout(text, &savedLayout);
            if (!haveLayout) error = "unrecognized or malformed layout";
        }
        if (!error.empty()) {
            layoutReadable = false;
            std::fprintf(stderr, "nexus: %s could not be restored (%s); leaving the file in place\n",
                         layoutStore.where.c_str(), error.c_str());
        }
    }
    TabLayout layout(std::move(savedLayout));
    if (tabGiven) layout.personSelected();
    std::vector<std::pair<std::size_t, std::string>> reopen;
    if (haveLayout) {
        reopen = layout.reopenTerminals(model);
        const auto savedTerminals = std::count_if(layout.saved().tabs.begin(), layout.saved().tabs.end(),
            [](const auto& row) { return row.key.starts_with("terminal:"); });
        if (static_cast<std::size_t>(savedTerminals) > reopen.size())
            std::fprintf(stderr, "nexus: the saved layout contains %zu terminals; reopening the first %zu\n",
                         static_cast<std::size_t>(savedTerminals), reopen.size());
    } else if (live) {
        std::string terminalsWarning;
        for (const std::string& dir : loadTerminals(terminalStore, &terminalsWarning))
            reopen.emplace_back(model.add_terminal(), dir);
        if (!terminalsWarning.empty()) std::fprintf(stderr, "nexus: %s\n", terminalsWarning.c_str());
    }
    App a;  // Destroy the embedded VM before process-level thread-local teardown.
#if defined(__linux__)
    a.home = home;
#endif
    if (live && !home.empty()) {
        const auto traceStore = writer.wrap(frameTraceStore(home + "/performance.jsonl"));
        a.frameTrace.write = [traceStore](const std::string& batch) { std::string why; traceStore.write(batch, &why); };
    }
    a.model = &model;
    a.view.model = &model;
    a.view.look = &a.look;
    if (live && !home.empty()) {
        a.sounds.keep(home, server ? server : "");
    }
    // /quit ends this window only: the loop stops as Command-Q's does, and no message goes to the server or any AI.
    a.view.quit = [&a] { if (a.window) prAppStop(prStudioWindowApp(a.window)); };
    a.host.model = &model;
    a.host.view = &a.view;
    if (live) {
        if (!home.empty()) {
            a.view.application->watch(home + "/policy.bundle.json");
            // An applied bundle that differs from this build's rules is the person's customization: the client log
            // says so, the transcript does not (policy/stale.h clientBundleNote, docs/policy.md).
            const auto note = policy::clientBundleNote(home + "/policy.bundle.json");
            if (!note.log.empty()) std::fprintf(stderr, "nexus: %s\n", note.log.c_str());
            if (!note.transcript.empty()) a.view.problem = note.transcript;
        }
        a.host.layout = std::move(layout);
        a.host.layoutStore = layoutReadable ? &layoutStore : nullptr;
        a.view.restoreTabLayout = [&a] {
            if (!a.view.windowApp.layoutGeneration) return;
            a.host.groupPolicyReady = true;
            a.host.restoreLayout();
        };
        a.view.windowApp.update(*a.view.application, "dashboard", {}, false, false, 0, model.tab_count(), {});
        model.set_tab_groups(a.view.windowApp.groups);
        model.select_tab(savedTabPosition(model, SavedTab{}));
        a.view.restoreTabLayout();
        if (haveLayout && !tabGiven) tab = model.active() + 1;
    }
    // Device authentication belongs to the OS session. Keep the historical lock-screen fixture available for
    // screenshot tests, without constructing a lock, authenticator, idle timer or event watcher in a live client.
    if (lockedShot) {
        a.lock = std::make_unique<WindowLock>(kLockIdleMinutesDefault * 60, systemLockAuthenticator(),
                                            lockHooks(a, false));
    }
    // The window opens on the tab --tab names; without it, on the tab selected when nexus last quit, found by who it is
    // or, for a terminal, by its place among the terminals (tab_order.h), or the first tab. A saved AI's tab is
    // selected once the server's AIs arrive (sync/ai_strip.h). A --tab past the tabs there at launch, with a
    // server, is judged once the server's AIs have arrived (below, after the link starts). A screenshot without
    // --tab uses the state file's primary chat when present, or the first tab.
    SavedTab savedTab;
    bool savedSelection = haveLayout && !a.host.layout.saved().selected.empty();
    if (!tabGiven && live && !haveLayout) {
        std::string selectionWarning;
        savedTab = loadSavedTab(selection, &selectionWarning, &savedSelection);
        if (!selectionWarning.empty())
            std::fprintf(stderr, "nexus: %s\n", selectionWarning.c_str());
        tab = savedTabPosition(model, savedTab) + 1;
    }
    const bool tabWaits = sync::tabWaitsForAIs(tabGiven, server != nullptr, tab, model.tab_count());
    if ((model.tab_count() != 0 || tabGiven) && !tabWaits) {
        if (tab < 1 || !model.select_tab(tab - 1)) {
            std::fprintf(stderr, "nexus: no tab %zu (there are %zu)\n", tab, model.tab_count());
            return 2;
        }
    }

    // The tab selected at launch is no choice of the person's (FrameHost::personSelected): only a later one is.
    if (model.tab_count() != 0) {
        a.view.selectedId = model.tab(model.active()).id;
    }
    // The screenshot stays opaque: an offscreen frame has nothing behind it to show through.
    a.overlay = !windowed && shot == nullptr;
    a.look.overlay = a.overlay;
    // Escape hides the overlay, as the hotkey does; a normal window has nothing to hide.
    if (a.overlay)
        a.view.hide = [&a] { carryOut(a, a.rules.escape(overlayVisible(a))); };
    // The AIs' order is saved as the person moves a tab, once the server's AIs are in the strip: a move before
    // them (a terminal's) leaves the saved order as it was.
    if (!fromState) {
        a.view.moved = [&a] {
            a.host.keepTerminals();
            if (!a.host.strip.taken()) {
                return;
            }
            std::string error;
            if (!saveTabOrder(order, model, &error))
                std::fprintf(stderr, "nexus: %s\n", error.c_str());
        };
    }
    // Each change of the selected tab, and of the terminal tabs, is saved as it happens, so a quit of any kind leaves
    // them saved. A screenshot saves nothing.
    // A saved AI's tab is selected when the server's AIs arrive; until then nothing overwrites it. The drafts
    // kept for AIs without a tab are saved as they change, unless their file did not read (tab_order.h).
    const bool waitForSaved = live && server != nullptr && savedTab.kind == TabKind::AI;
    a.host.strip = sync::AIStrip(std::move(savedOrder), waitForSaved ? savedTab.name : std::string(),
        std::move(kept));
    if (tabGiven || (savedSelection && !waitForSaved)) a.host.strip.personSelected();
    if (live) {
        a.host.keep = true;
        a.host.terminalStore = &terminalStore;
        a.host.selectionStore = &selection;
        a.host.keptStore = keptReadable ? &keptDrafts : nullptr;
        a.host.composers = ComposerKeeper(std::move(composers));
        a.host.composerStore = composersReadable ? &composerStore : nullptr;
        a.reopen = std::move(reopen);
        a.view.selected = [&a] { a.host.personSelected(); };
    }
    // The text scale the person last chose, applied at the first frame, and each change saved as it is applied. A
    // screenshot draws at the default scale and saves nothing.
    if (live) {
        std::string scaleWarning;
        a.view.askedTextSteps = loadTextScale(scale, -a.view.windowApp.surface.ui.stepsDown(), a.view.windowApp.surface.ui.stepsUp(), &scaleWarning,
            a.view.windowApp.surface.ui.defaultSteps(false));
        if (!scaleWarning.empty())
            std::fprintf(stderr, "nexus: %s\n", scaleWarning.c_str());
        a.view.scaled = [&a] {
            std::string error;
            if (!saveTextScale(scale, a.look.textSteps, &error))
                std::fprintf(stderr, "nexus: %s\n", error.c_str());
        };
        // Hide mode (Command-H, docs/policy.md "Hide mode"): on unless the person last turned it off, and each change
        // saved as it is made. A screenshot shows every entry and saves nothing.
        std::string hideWarning;
        a.view.hideMode = loadHideMode(hideStore, &hideWarning);
        if (!hideWarning.empty())
            std::fprintf(stderr, "nexus: %s\n", hideWarning.c_str());
        a.view.hideModeChanged = [&a] {
            std::string error;
            if (!saveHideMode(hideStore, a.view.hideMode, &error))
                std::fprintf(stderr, "nexus: %s\n", error.c_str());
        };
    }
    a.host.hitch = &a.hitch;
    a.restartFrom = std::move(restartFrom);
    a.restored = std::move(restored);
    // /restart (client_restart.h): this window's side of the handshake, over its own processes, lock, hotkey and files.
    if (live && !home.empty()) {
        struct Saved {
            std::vector<std::pair<std::string, std::string>> drafts;
            bool kept = false;      // the drafts went into the kept drafts' file, to be taken back on a failure
            bool released = false;  // the client home's lock and the hotkey were let go
        };
        auto saved = std::make_shared<Saved>();
        const std::string statePath = home + "/" + kRestartStateFile;
        const std::string keptHost = server ? server : "";
        RestartPorts ports;
        ports.save = [&a, saved, statePath, keptHost](std::string* why) {
            *saved = Saved{};
            // Every AI tab's held message and draft as they are now, into the composers' file the new window reads:
            // held comes back held. Only where that file cannot be written (it did not read, or the server cannot
            // key an entry) do they go the old way, joined into one draft through the kept drafts and restart.txt.
            a.host.keepComposers();
            if (!a.host.composerStore || !keptServer(keptHost))
                saved->drafts = restartDrafts(*a.model);
            if (a.host.keptStore && keptServer(keptHost) && !saved->drafts.empty()) {
                if (!saveKeptChange(*a.host.keptStore, KeptChange{keptHost, saved->drafts, {}}, why)) return false;
                saved->kept = true;
            }
            // The selected tab, the layout and the terminals as they are now (each is saved as it changes, too).
            if (a.terminals) a.terminals->readDirectories();
            a.host.keepTerminals();
            a.host.keepSelection();
            RestartState state;
            state.overlayVisible = a.overlay && overlayVisible(a);
            state.drafts = saved->drafts;
            PrAppDisplayPosition place{};
            if (!a.overlay && a.window && prAppWindowPosition(prStudioWindowAppWindow(a.window), &place)) {
                state.havePosition = true;
                state.display = place.display;
                state.x = place.position.x;
                state.y = place.position.y;
                state.width = unsigned(a.view.extent.x);
                state.height = unsigned(a.view.extent.y);
            }
            if (!fileTabOrderStore(statePath).write(formatRestartState(state), why)) return false;
            writer.flush();
            writer.hold();
            return true;
        };
        ports.spawn = [&a, args = restartArguments(launchArgs)](std::string* why) {
            a.restartChild = std::make_unique<RestartChild>();
            return a.restartChild->start(currentExecutable(), args, why);
        };
        ports.release = [&a, saved] {
            if (a.overlay && a.window) prAppHotkeyUnregister(prStudioWindowApp(a.window), kHotkeyTag);
            releaseClientHome();
            saved->released = true;
        };
        ports.poll = [&a] { return a.restartChild ? a.restartChild->poll() : RestartSignal::Gone; };
        ports.stop = [&a](bool force) { if (a.restartChild) a.restartChild->stop(force); };
        ports.ended = [&a] { return !a.restartChild || a.restartChild->ended(); };
        ports.reclaim = [&a, saved, home, statePath, keptHost](std::string* why) {
            a.restartChild.reset();
            bool ok = true;
            if (saved->released) {
                std::string claimWhy;
                if (!claimClientHome(home, &claimWhy)) {
                    *why = claimWhy.empty() ? "another nexus window now holds the client home, so this one saves "
                        "nothing more" : claimWhy;
                    writer.discard();
                    ok = false;
                }
                if (a.overlay && a.window)
                    prAppHotkeyRegister(prStudioWindowApp(a.window), a.registeredHotkey, kHotkeyTag);
            }
            if (ok) {
                writer.resume();
                a.host.composers.resend();  // whatever the new window wrote, this one's are written again
                if (saved->kept) {
                    std::string ignored;
                    saveKeptChange(*a.host.keptStore, KeptChange{keptHost, {}, saved->drafts}, &ignored);
                }
            }
            std::error_code ignored;
            std::filesystem::remove(statePath, ignored);
            *saved = Saved{};
            return ok;
        };
        ports.exit = [&a] {
            writer.discard();   // nothing this window still has to write lands over what the new one reads
            if (a.window) {
                prAppWindowSetVisible(prStudioWindowAppWindow(a.window), false);
                prAppStop(prStudioWindowApp(a.window));
            }
        };
        ports.failed = [&a](const std::string& why) {
            std::fprintf(stderr, "nexus: /restart: %s; this window keeps running\n", why.c_str());
            a.view.problem = "Restart failed: " + why + ". This window keeps running.";
            requestFrame(a);
        };
        a.restart = std::make_unique<ClientRestart>(std::move(ports));
        a.view.restartClient = [&a] {
            if (!a.window) return;
            if (a.restart->begin(lockNow()))
                prAppTimerSet(prStudioWindowApp(a.window), kRestartTag, kRestartPollSeconds, kRestartPollSeconds);
        };
    }
#if NEXUS_LIVE_LINK
    if (server != nullptr) {
#if NEXUS_LINK
        link::ClientLink::Options options;
        if (std::string why; !link::sshHostUsable(server, &why)) {
            std::fprintf(stderr, "nexus: the server: %s\n", why.c_str());
            return 2;
        }
        options.bootstrap.host = server;
        // --server-command, else the config's server-command: run in place of nexus-server new (the mock, docs/mock.md).
        const std::string command = serverCommand != nullptr ? serverCommand : clientConfig().serverCommand;
        // The server on this machine (no server named): `nexus-server new` run here, with no ssh, so a Mac needs no
        // Remote Login and no key to itself; the one `nexus server setup` placed, by its path, since a login shell's
        // PATH need not hold ~/.local/bin (docs/setup.md).
        if (localServer && command.empty()) {
            options.bootstrap.local = true;
            options.ip = "127.0.0.1";
            if (const char* homeVar = std::getenv("HOME"); homeVar != nullptr && *homeVar == '/') {
                const std::string placed = std::string(homeVar) + "/.nexus/server/current/bin/nexus-server";
                std::error_code ec;
                if (std::filesystem::exists(placed, ec)) options.bootstrap.command = {placed, "new"};
            }
            a.host.localServer = true;
        }
        if (!command.empty()) {
            std::string why;
            if (!link::serverCommandWords(command, &options.bootstrap.command, &why)) {
                std::fprintf(stderr, "nexus: --server-command: %s\n", why.c_str());
                return 2;
            }
        }
#else
        // On Windows the link runs inside WSL2 (relay/relay_port.h): for "localhost" the server in WSL2 beside it, for
        // another host over ssh from WSL2. In a test build only (CMake option NEXUS_TEST_WSL_RELAY, never a release),
        // NEXUS_WSL_RELAY, when set, is the relay's command there instead of ~/.local/bin/nexus-link-relay
        // (relay/relay_words.h): the program, then what follows the host (a test's `-- COMMAND`), split at spaces.
        relay::RelayPort::Options options;
        options.host = server;
        // An attachment's upload reaches the server as the link does, through wsl.exe (command.h receiveCommand).
        a.host.wsl = systemWsl();
        options.wsl = a.host.wsl;
#if defined(NEXUS_TEST_WSL_RELAY)
        if (const char* relayWords = std::getenv("NEXUS_WSL_RELAY")) {
            std::istringstream words(relayWords);
            for (std::string word; words >> word;) options.relay.push_back(word);
        }
#endif
        // --server-command, else the config's server-command, as on macOS and Linux: the relay runs it inside WSL2 in
        // place of nexus-server new (`-- COMMAND`, link/relay_main.cpp), with ssh from WSL2 for another host.
        const std::string command = serverCommand != nullptr ? serverCommand : clientConfig().serverCommand;
        if (!command.empty()) {
            std::string why;
            if (!relay::relayWithServerCommand(&options.relay, command, &why)) {
                std::fprintf(stderr, "nexus: --server-command: %s\n", why.c_str());
                return 2;
            }
        }
#endif
        options.wake = [&a] {
            if (PrApp* app = a.wakeApp.load())
                prAppWake(app);
        };
        a.host.uploadWake = options.wake;
        a.host.signIn.wake = options.wake;
        // Attention (frame_host.h): the person sees this window while it is shown and has the keyboard; on macOS,
        // Windows and Linux a session that needs them, unseen, posts a system notification, and a click on it shows
        // that AI's tab.
        a.host.attending = [&a] { return a.window != nullptr && overlayVisible(a) && overlayActive(a); };
#if NEXUS_MACOS || defined(_WIN32) || defined(__linux__)
        notificationsStart(options.wake);
        // `active`: whether nexus's window has the keyboard as the notice is posted (notice_look.h).
        a.host.notify = [&a](const FrameHost::Notice& n) {
            postNotification(n.session, n.title, n.body, n.sound, n.whenActive, a.window != nullptr && overlayActive(a));
        };
        a.host.withdrawNotice = [](sync::SessionId session) { withdrawNotification(session); };
#endif
#if NEXUS_LINK
        a.link = std::make_unique<link::ClientPort>(std::move(options));
#else
        a.link = std::make_unique<relay::RelayPort>(std::move(options));
#endif
        a.host.connect(a.link.get(), server);
        // A --tab past the tabs at launch names an AI's tab, perhaps, that the server's AIs bring: the window
        // waits for them, up to kTabWaitSeconds or until the link fails, before it judges the tab, and opens on it.
        if (tabWaits) {
            const auto nowMs = [] {
                return static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            };
            const long long until = nowMs() + kTabWaitSeconds * 1000LL;
            while (sync::tabWaitGoesOn(a.host.strip, a.host.phase == sync::LinkPhase::Failed, nowMs(), until)) {
                a.host.pollLink();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            if (tab < 1 || !model.select_tab(tab - 1)) {
                std::fprintf(stderr, "nexus: no tab %zu (there are %zu%s)\n", tab, model.tab_count(),
                    a.host.strip.taken() ? "" : ", and the server's AIs did not arrive in time");
                return 2;
            }
            a.view.selectedId = model.tab(model.active()).id;
        }
    }
    // --state: the server's state from a file, as the window holds it once the server is heard (or, with --lost, once
    // it has lost the server).
    if (fromState) {
        a.host.showState(held, lost);
        a.statePages = false;
        a.view.hideMode = hideShot;
        // --help-sheet: the sheet over the whole window, as /help opens it, scrolled --help-scroll px down.
        if (helpShot && openHelp(a.view) && helpScroll > 0) a.view.help.scrollTo = helpScroll;
        // --ask-code: the sign-in code's ask card over the page, as it opens: an empty field with the caret in it.
        if (askShot) {
            struct ShotAsk final : Secrets {
                SecretAsk ask;
                std::string text;               // the card as it opens: an empty field, the caret in it
                const SecretAsk* showing() override { return &ask; }
                std::string_view typed() override { return text; }
                void type(std::string_view) override {}
                void submit() override {}
                void cancel() override {}
            };
            static ShotAsk shotAsk;
            shotAsk.ask = SecretAsk{LinkSecrets::kCodeAsk | 1, "antigravity-main", a.view.windowApp.surface.words.sign_in_code_name,
                                    std::string(), a.view.windowApp.surface.words.sign_in_code_hint};
            a.view.secrets = &shotAsk;
            // The outline held lit, as with idle animation off: the bright end of its pulse, not wherever the shot's
            // clock falls in it.
            a.view.stillModalOutline = true;
        }
    }
#endif
    // --demo: sample entries after what the state file holds, in the active tab if it is an AI's.
    if (demo && model.tab_count() != 0 && model.tab(model.active()).kind == TabKind::AI) {
        seedDemo(model, model.active());
    }
    // --demo-image: a person's message holding the image, then text, in the active tab if it is an AI's.
    if (demoImage != nullptr) {
        std::ifstream in(demoImage, std::ios::binary);
        auto bytes = std::make_shared<std::string>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (!in.good() && !in.eof()) {
            std::fprintf(stderr, "nexus: --demo-image %s could not be read: %s\n", demoImage, std::strerror(errno));
            return 2;
        }
        if (model.tab_count() == 0 || model.tab(model.active()).kind != TabKind::AI) {
            std::fprintf(stderr, "nexus: --demo-image needs an AI's tab to show it in (--state, --tab)\n");
            return 2;
        }
        const std::string path = "incoming/demo/image.png";
        const std::size_t before = a.view.sentPictures.size();
        a.view.keepSentPicture(model.tab(model.active()).id, path, std::move(bytes));
        if (a.view.sentPictures.size() == before) {
            std::fprintf(stderr, "nexus: --demo-image %s is not an image nexus shows (a PNG or JPEG)\n", demoImage);
            return 2;
        }
        model.append(model.active(), Entry{EntryKind::Person,
            path + "\nHere are benchmarks Eris is running on her erisinky with results."});
    }
    // The rest of the demo's attachments, each read whole from its file: a message holding only an image
    // (--demo-image-alone), an attachment waiting above the prompt to go with the next message (--demo-pending), and a
    // held message (--demo-held, the queued bubble).
    const auto readDemo = [](const char* file, std::string& out) {
        std::ifstream in(file, std::ios::binary);
        out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        if (in.good() || in.eof()) return true;
        std::fprintf(stderr, "nexus: %s could not be read: %s\n", file, std::strerror(errno));
        return false;
    };
    if ((!demoImageAlone.empty() || !demoPending.empty() || demoHeld != nullptr) &&
            (model.tab_count() == 0 || model.tab(model.active()).kind != TabKind::AI)) {
        std::fprintf(stderr, "nexus: --demo-image-alone, --demo-pending and --demo-held need an AI's tab (--state, --tab)\n");
        return 2;
    }
    for (std::size_t n = 0; n < demoImageAlone.size(); ++n) {
        auto bytes = std::make_shared<std::string>();
        if (!readDemo(demoImageAlone[n], *bytes)) return 2;
        const std::string path = "incoming/demo-alone-" + std::to_string(n) + "/image.png";
        const std::size_t before = a.view.sentPictures.size();
        a.view.keepSentPicture(model.tab(model.active()).id, path, std::move(bytes));
        if (a.view.sentPictures.size() == before) {
            std::fprintf(stderr, "nexus: --demo-image-alone %s is not an image nexus shows (a PNG or JPEG)\n", demoImageAlone[n]);
            return 2;
        }
        model.append(model.active(), Entry{EntryKind::Person, path});
    }
    if (!demoPending.empty()) {
        a.demoPending = std::make_unique<PromptAttachments>();
        for (const char* file : demoPending) {
            auto bytes = std::make_shared<std::string>();
            if (!readDemo(file, *bytes)) return 2;
            const std::string name = std::filesystem::path(file).filename().string();
            const auto id = a.demoPending->begin(model.tab(model.active()).id, name);
            a.demoPending->finish(id, std::move(bytes));
        }
        a.view.attachments = a.demoPending.get();
    }
    if (demoHeld != nullptr) {
        model.set_draft(model.active(), demoHeld);
        model.hold_draft(model.active());
    }
    a.bench = bench;
    a.machines = std::move(machines.machines);
    a.demoTerminal = demoTerminal;
    a.sessionMenuShot = sessionMenuShot && fromState;
    a.archiveShot = archiveShot && fromState;
    a.backdrop = backdrop && shot != nullptr;
    if (a.backdrop)
        a.look.overlay = true;
    a.fonts = prFontSetCreate(nullptr);
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    prFontSetSetSystem(a.fonts, system);
    prFontSetSetDefaultFamily(a.fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
    // The fallback fonts (emoji, CJK, ...) loaded on a thread of their own while nothing shows, before a frame needs
    // them; a screenshot loads them as it sets its text.
    std::unique_ptr<FontPrefetch> prefetch;
    if (shot == nullptr)
        prefetch = std::make_unique<FontPrefetch>(a.fonts);

    int code = 0;
    if (shot != nullptr) {
        // A fullscreen-sized frame of the main display (a 1000x780 window with --windowed).
        float w = 1000, h = 780, ratio = 2;
        if (shotWidth == 0 && !windowed && !mainDisplay(&w, &h, &ratio)) {
            std::fprintf(stderr, "nexus: no main display to size the screenshot by\n");
            code = 1;
        } else {
            if (shotWidth > 0) {
                w = shotWidth;
                h = shotHeight;
            }
            code = screenshot(a, shot, PrVec2{w, h}, ratio);
        }
    } else {
        // The overlay opens hidden at the size Prax holds it to; each show gives it the whole screen (carryOut).
        PrStudioWindowDesc window{
            .title = "nexus",
            .extent = {uint32_t(a.view.windowApp.surface.ui.window_width), uint32_t(a.view.windowApp.surface.ui.window_height)},
            .role = a.overlay ? PrAppWindowRole(PrAppWindowRole_Overlay) : PrAppWindowRole(PrAppWindowRole_Normal),
            .backdrop = a.overlay ? overlayBackdrop(a.view.windowApp.surface.flags.overlay_blur) : PrAppWindowBackdrop(PrAppWindowBackdrop_Opaque),
            .transparent = a.overlay,
            .hidden = a.overlay,
            .placement = PrAppWindowPlacement_Center,
            // Prax negotiates an extended-range surface on HDR displays and an SDR surface elsewhere.
            .intent = PrGpuSwapChainIntent_Hdr,
            .open = open,
            .palette = palette,
            .beginFrame = beginFrame,
            .event = event,
            .build = build,
            .laidOut = laidOut,
            .close = closeWindow,
            .trace = trace,
            .context = &a,
        };
        PrAppOptions options = prAppOptionsDefault();
        options.windowModel = PrAppWindowModel_Desktop;
        if (a.overlay && a.view.windowApp.surface.flags.overlay_accessory)
            options.presence = PrAppPresence_Accessory;
        // start() creates the overlay's window itself, so that nexus holds it before its first frame.
        a.overlayWindow = a.overlay ? &window : nullptr;
        a.shownBackdrop = window.backdrop;  // until a frame says which it shows (beginFrame)
        // The codecs Prax decodes a font's image glyphs with (a bitmap emoji font's: Apple Color Emoji, Noto Color
        // Emoji). Without them Prax has no decoder for such a glyph: an emoji took its width in the line and drew
        // nothing.
        const std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> glyphCompress(
            prCompressCodecSetCreateDefault(), prCompressCodecSetDestroy);
        const std::unique_ptr<PrImageCodecSet, decltype(&prImageCodecSetDestroy)> glyphImages(
            glyphCompress ? prImageCodecSetCreateDefault(glyphCompress.get()) : nullptr, prImageCodecSetDestroy);
        PrStudioAppDesc desc{.fonts = a.fonts, .options = &options, .compress = glyphCompress.get(),
            .images = glyphImages.get(), .window = a.overlay ? nullptr : &window,
            .lastWindow = PrStudioAppLastWindow_Stop, .start = start, .event = appEvent, .shutdown = shutdown,
            .context = &a};
        PrStatus status = prStudioAppRun(&desc);
        if (status == PrStatus_NotSupported)
            std::fprintf(stderr, "nexus: no GPU device to render with\n");
        else if (status != PrStatus_Ok)
            std::fprintf(stderr, "nexus: the window could not open or the run could not start (status %d)\n",
                int(status));
        if (status != PrStatus_Ok || a.failed)
            code = 1;
#if NEXUS_LIVE_LINK
        a.link.reset();     // mosh's shutdown (the relay's, on Windows), so the server ends this session
#endif
        printStats(a.stats);
    }
    prefetch.reset();
    prFontSetDestroy(a.fonts);
    prFontSystemDestroy(system);
    return code;
}
