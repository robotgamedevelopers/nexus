// nexus on iOS and iPadOS: the window as a UIKit app (Prax's UIKit backend through its Studio app), filling its scene
// on iPhone and iPad. A second client of nexus-server, a thin portal as the desktop window is (AGENTS.md): it sends the
// person's input and shows the server's state. There is no overlay and no hotkey (an app's window is the system's to
// show), and what an iOS app cannot run is left out of this build (platform.h NEXUS_PROCESSES): no shell of its own (a
// terminal tab shows one that runs on the server, remote_terminals.h) and no attachment upload. The sprint tab shows
// the board at the address the server sends (board.h offer).
//
// It reaches nexus-server as the desktop window does, over mosh's transport after `nexus-server new` over ssh
// (link/client.h), with the ssh inside the app (link/inapp_ssh.h): the server is `--server user@host`, the client
// config's `server user@host` (client_home.h), or the one the person gives the window, which asks at first launch
// and keeps it (server_choice.h), with a way to change it under the link's line.
//
// Launched with `--state FILE`, the window shows a server's state file as the desktop's `--screenshot --state` draws
// it (state_window.h), live; `--lost` with it shows it as once the server is lost.
//
// --server-command WORDS, or the client config's `server-command`, is what the link runs there in place of
// `nexus-server new` (link/bootstrap.h serverCommandWords), as on the desktop: the mock's command (docs/mock.md). A
// device key behind nexus-ios-gate runs only nexus-server new and history-page, so the gate refuses any other.
//
// --ssh-port N is the port of the server's sshd when it is not 22, such as a test's own sshd (a launch argument only).
//
// The window is locked (client_lock.h, ios_lock.h): until the device's owner passes Face ID or Touch ID (or the
// passcode) it draws the lock screen alone and no input reaches nexus, and it locks again when the app goes to the
// background or goes inactive (the app switcher), when the device's screen locks, and at the idle timeout. While it is
// not active the window is covered, so the app switcher's snapshot shows nothing of nexus.
//
// On an iPhone the window takes the phone's form (docs/voice.md): a menu of the tabs, one tab at a time, and voice: the
// microphone's speech recognized on the device and sent as the prompt, to the AI named or the one showing, and the
// reply spoken back (voice_window.h). `--idiom phone|pad` gives a device's form in place of its own; `--tab N` opens
// the phone on tab N rather than its menu; `--voice-file AUDIO` recognizes the audio file in place of the microphone
// (the same recognizer: for trying voice in the simulator, which has no microphone of its own); and
// `--recognize AUDIO [--ais a,b]` only recognizes the file, prints what was heard and where it goes, and exits
// (tests/ios, the speech functional test).
//
// Usage (as the simulator or devicectl passes a launch's arguments):
//   nexus [--server USER@HOST [--ssh-port N] [--server-command WORDS] | --state FILE [--lost]] [--idiom phone|pad]
//         [--tab N] [--voice-file AUDIO]
//   nexus --recognize AUDIO [--ais NAME,NAME]

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "pr/app_select.h"
#include "prax_compat.h"
#include "pr/app_device.h"
#include "pr/draw_select.h"
#include "pr/gpu_select.h"
#include "pr/compress_select.h"
#include "pr/image_select.h"
#include "pr/font_set.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/font_select.h"
#endif
#include "pr/hash.h"
#include "pr/kit.h"
#include "pr/kit_theme.h"
#include "pr/studio_app.h"
#include "pr/studio_window.h"
#include "pr/text_font.h"
#include "pr/time.h"
#include "pr/ui.h"
#include "pr/ui_records.h"

#include "board.h"
#include "client_lock.h"
#include "client_lock_platform.h"
#include "client_home.h"
#include "frame_host.h"
#include "hitch.h"
#include "frame_trace.h"
#include "ios_launch.h"
#include "ios_lock.h"
#include "keyboard_room.h"
#include "keyboard_start.h"
#include "link/bootstrap.h"
#include "idiom.h"
#include "link/client_port.h"
#include "link/inapp_ssh.h"
#include "model.h"
#include "platform.h"
#include "touch_attention.h"
#include "server_choice.h"
#include "ui_sounds.h"
#include "state_window.h"
#include "style.h"
#include "tab_order.h"
#include "url_opener.h"
#include "remote_terminals.h"
#include "view.h"
#include "window_app.h"
#include "voice/speech.h"
#include "voice_window.h"

#if NEXUS_PROCESSES
#error "src/main_ios.cpp is the iOS app's: build it for iOS only (cmake/ios.cmake)"
#endif

namespace {

using namespace nexus;

struct App {
    Model* model = nullptr;
    View view;
    UiSounds sounds;    // the window's sounds, the path every client shares (ui_sounds.h)
    FrameTrace frameTrace;
    Look look;
    PrFontSet* fonts = nullptr;
    PrStudioWindow* window = nullptr;
    std::unique_ptr<UrlOpener> urls;
    FrameHost host;
    std::shared_ptr<std::atomic<PrApp*>> wakeApp = std::make_shared<std::atomic<PrApp*>>(nullptr);   // while the window is open: for the link's thread and notification delegate to wake it
    std::unique_ptr<link::ClientPort> link;
    bool linked = false;                    // the window reaches a server (not a state file): it has the sprint tab
    std::string home;                       // the client home, for the board's storage
    std::unique_ptr<PraxBoard> board;       // the sprint tab's page, while the window is open
    TextInputStart textInput;               // whether the frames edit text, for the keyboard's start (keyboard_start.h)
    PrAppInsets safeArea{};                 // the frame's safe area, which Prax pads the window's panel by
    float keyboardRoom = 0;                 // px of content above the on-screen keyboard this frame; 0: none covers it
    // The client lock (client_lock.h, ios_lock.h): nothing of nexus is drawn and no input reaches it until the device's
    // owner passes Face ID, Touch ID or the passcode. Made in main, before the window opens.
    std::unique_ptr<ClientLock> lock;
    std::unique_ptr<IosLock> iosLock;
    std::unique_ptr<LockAuthenticator> authenticator;
    // The authenticator's answers, from its thread to the window's, taken at the next frame. Shared with what posts
    // them, so that an answer the system gives after the window has gone lands here, not in a freed App (as main.cpp).
    struct LockInbox {
        LockMailbox mail;
        std::atomic<PrApp*> app{nullptr};
    };
    std::shared_ptr<LockInbox> lockInbox = std::make_shared<LockInbox>();
    std::string lockMethod;                 // how the lock screen names the authentication: "Face ID or your passcode"
    UiText lockWords;                       // the profile's words lockMethod was named in
    LockState lockShown = LockState::Locked; // the lock's state as the window last showed it
    bool voiceLive = false;                  // the voice ran at the last frame: nexus was unlocked and showing
    // The terminal tabs, whose shells run on the server (remote_terminals.h), while the window is open and linked.
    std::unique_ptr<RemoteTerminals> terminals;
    std::unique_ptr<VoiceWindow> voice;
    // What the window keeps for its server (tab_order.h ServerKept), set up once the server is known (keepServer): the
    // kept files' writer and stores, and what the AI strip starts from, as keepHome read it.
    StoreWriter* writer = nullptr;
    KeptDraftsStore keptDrafts;
    ComposerStore composerStore;
    std::vector<std::string> savedOrder;
    std::string savedAI;                    // the saved tab's AI, which waits for its tab; empty: none waits
    bool chose = false;                     // the strip's selection is the person's (AIStrip::personSelected)
    HitchDetector hitch{HitchClock{[](void*) { return prTimeMonotonicMilliseconds(); }, nullptr},
        HitchLog{[](void*, const char* line) { std::fprintf(stderr, "%s\n", line); }, nullptr}};
};

// The server the window asks for when nothing names one (server_choice.h), kept in its home's server.txt. The
// first one kept starts the link; a change made while linked is kept for the next launch, as the window's link is to
// one server for the life of the process (frame_host.h connect), and the dialog says so.
struct AskedServer : ServerChoice {
    TabOrderStore store;
    std::string kept;               // the server kept, or empty for none
    std::string field;              // the dialog's field
    std::string why;                // the last Enter's answer, when it was not simply taken
    bool open = false;
    bool linked = false;            // a link was started this launch
    std::function<void(const std::string&)> start;  // the first server kept: start the link to it

    bool asking() override { return open; }
    std::string_view current() override { return kept; }
    std::string_view typed() override { return field; }
    std::string_view problem() override { return why; }
    void type(std::string_view text) override {
        field = std::string(text);
        why.clear();
    }
    void submit() override {
        std::string address;
        std::string reason;
        if (!parseServerAddress(field, true, &address, &reason)) {
            why = reason;
            return;
        }
        if (address != kept && !store.write(formatServerFile(address), &reason)) {
            why = reason;
            return;
        }
        const bool changed = address != kept;
        kept = address;
        field = address;
        if (linked && changed) {
            why = "Kept. nexus connects to " + address + " the next time it opens.";
            return;
        }
        why.clear();
        open = false;
        if (!linked && start) {
            linked = true;
            start(address);
        }
    }
    void change() override {
        field = kept;
        why.clear();
        open = true;
    }
    void cancel() override {
        if (!kept.empty()) open = false;
    }
};

// A token of this launch's, which names the terminals this window asks the server for (TerminalView::opener): random,
// so that two devices' windows never take each other's new terminal for their own.
std::string windowToken() {
    std::random_device random;
    char token[33];
    std::snprintf(token, sizeof token, "%08x%08x%08x%08x", random(), random(), random(), random());
    return std::string("ios-") + token;
}

App& appOf(void* context) {
    return *static_cast<App*>(context);
}

// The client lock's part of the window (ios_lock.h). The tag of its idle timer among the app's timers.
constexpr std::uint64_t kLockTimer = 0x6c6f636b;  // "lock"

// The lock screen (View::lockScreen) while nexus is not unlocked, and none once it is. Each change is said on stderr
// (the device's console), and an unlock lets a sign-in claim its flow, which a locked window never does (main.cpp).
void syncLockScreen(App& a) {
    const ClientLock& lock = a.iosLock->lock();
    if (lock.state() != a.lockShown) {
        const LockState before = a.lockShown;
        a.lockShown = lock.state();
        if (lock.state() == LockState::Unlocked) {
            std::fprintf(stderr, "nexus: unlocked\n");
            a.host.signIn.shown();
        } else if (lock.state() == LockState::Locked) {
            std::fprintf(stderr, "nexus: %s (reason %d)\n", before == LockState::Unlocked ? "locked" : "not unlocked",
                int(lock.reason()));
        }
    }
    if (a.iosLock->frame()) {
        a.view.lockScreen.reset();
        return;
    }
    // The lock screen speaks the profile's words (ui_text lock_*); the method's name is asked again only when they change.
    const UiText& words = a.view.windowApp.surface.words;
    if (!(words == a.lockWords)) {
        a.lockWords = words;
        a.lockMethod = a.authenticator->method(words);
    }
    a.view.lockScreen = View::LockScreen{lockTitle(lock.state(), words),
        lockMessage(lock.state(), lock.reason(), a.lockMethod, a.iosLock->detail(), kLockInput, words)};
}

IosLifecycle iosLifecycle(PrAppLifecycle lifecycle) {
    switch (lifecycle) {
    case PrAppLifecycle_Active: return IosLifecycle::Active;
    case PrAppLifecycle_Inactive: return IosLifecycle::Inactive;
    default: return IosLifecycle::Background;
    }
}

// The window opened: the lock asks the system through it, and covers it for the app switcher; a timer each second
// counts the idle time; and the app's state now is the lock's first (an app launched active asks at once).
void startLock(App& a, PrStudioWindow* window) {
    PrApp* app = prStudioWindowApp(window);
    IosLockSystem system;
    system.request = [&a](std::uint64_t attempt) {
        PrSurface surface{};
        if (a.window) praxAppWindowSurface(prStudioWindowAppWindow(a.window), &surface);
        a.authenticator->request(attempt, surface, [inbox = a.lockInbox](LockNotice notice) {
            inbox->mail.post(std::move(notice));
            if (PrApp* app = inbox->app.load()) prAppWake(app);
        });
    };
    system.cancel = [&a] { a.authenticator->cancel(); };
    system.cover = [&a](bool on) {
        PrSurface surface{};
        if (a.window && praxAppWindowSurface(prStudioWindowAppWindow(a.window), &surface) == PrStatus_Ok)
            iosCoverWindow(surface, on);
    };
    a.iosLock = std::make_unique<IosLock>(*a.lock, std::move(system));
    a.lockInbox->app = app;
    a.view.unlock = [&a] { a.iosLock->unlock(); };
    prAppTimerSet(app, kLockTimer, 1.0, 1.0);
    a.iosLock->lifecycle(iosLifecycle(prAppLifecycle(app)));
    syncLockScreen(a);
}

// The window closing: a prompt still up is taken down, and the lock stays as it is (locked, unless the window closes
// unlocked, when nothing more is drawn anyway).
void stopLock(App& a) {
    if (!a.iosLock) return;
    prAppTimerCancel(prStudioWindowApp(a.window), kLockTimer);
    a.lockInbox->app = nullptr;
    a.authenticator->cancel();
    a.view.unlock = nullptr;
    a.iosLock.reset();
}

// What the window keeps for `server`, the one its link is about to reach (main.cpp does the same at launch, where the
// server is known from the start): the drafts kept for AIs without a tab, given back as each AI's tab arrives, and
// every AI tab's held message and draft (tab_order.h ServerKept), each change then saved for that server. Before the
// link starts no state has come, so the strip has taken nothing and is made again from what keepHome read.
void keepServer(App& a, const std::string& server) {
    if (!a.home.empty()) a.sounds.keep(a.home, server);     // each conversation's /quiet, kept for this server
    if (!a.host.keep || a.host.strip.taken()) return;
    std::vector<std::string> warnings;
    ServerKept kept = loadServerKept(a.keptDrafts, a.composerStore, server, &warnings);
    for (const std::string& line : warnings) std::fprintf(stderr, "nexus: %s\n", line.c_str());
    a.host.strip = sync::AIStrip(a.savedOrder, a.chose ? std::string() : a.savedAI, std::move(kept.drafts));
    if (a.chose) a.host.strip.personSelected();
    a.host.keptStore = kept.draftsReadable ? &a.keptDrafts : nullptr;
    a.host.composers = ComposerKeeper(std::move(kept.composers));
    a.host.composerStore = kept.composersReadable ? &a.composerStore : nullptr;
}

// Saves every AI tab's held message and draft as they are now and waits for the write: the app is leaving the
// foreground or closing, and the system may end it without another frame (a swipe away in the app switcher).
void keepNow(App& a) {
    a.host.keepComposers();
    if (a.writer) a.writer->flush();
}

// The app's own events (PrStudioAppDesc::event): the local clock's timer, the app's lifecycle, the screen lock, and the
// lock's idle timer.
void appEvent(void* context, PrStudioApp*, const PrAppEvent* e) {
    App& a = appOf(context);
    if (e->kind == PrAppEventKind_Timer && e->tag == 5) {
        if (updateLocalCalendar(a.view.calendar) && a.window) prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
        return;
    }
    if (!a.iosLock || !a.window) return;
    PrApp* app = prStudioWindowApp(a.window);
    switch (e->kind) {
    case PrAppEventKind_LifecycleChanged:
        a.iosLock->lifecycle(iosLifecycle(prAppLifecycle(app)));
        if (prAppLifecycle(app) != PrAppLifecycle_Active) keepNow(a);
        break;
    case PrAppEventKind_ScreenLocked: a.iosLock->screenLocked(); break;
    case PrAppEventKind_Timer: {
        if (e->tag != kLockTimer) return;
        const bool was = a.iosLock->drawsContent();
        a.iosLock->tick(e->time);
        if (a.iosLock->drawsContent() == was) return;   // a frame only when the idle timeout locked it
        break;
    }
    default: return;
    }
    // The lock screen is drawn in the frame this asks for: on going inactive, before the system's snapshot.
    syncLockScreen(a);
    prAppWindowRequestFrame(prStudioWindowAppWindow(a.window));
}

bool open(void* context, PrStudioWindow* window) {
    App& a = appOf(context);
    updateLocalCalendar(a.view.calendar);
    prAppTimerSet(prStudioWindowApp(window), 5, 1, 1);
    a.window = window;
    a.wakeApp->store(prStudioWindowApp(window));
    startLock(a, window);
    PrKitTheme theme = windowTheme(a.fonts, false);
    prKitSetTheme(prStudioWindowKit(window), &theme);
    a.urls = std::make_unique<UrlOpener>(systemBrowser(prStudioWindowApp(window)));
    // A page's link that arrives while nexus is locked is not opened (ios_lock.h openWhileUnlocked).
    const auto logLine = [](const std::string& line) { std::fprintf(stderr, "nexus: %s\n", line.c_str()); };
    a.view.openLink = openWhileUnlocked(*a.lock, a.urls->handle(), logLine);
    a.host.signIn.openUrl = a.urls->handle();
    if (a.iosLock->drawsContent()) a.host.signIn.shown();   // locked, a sign-in waits for the unlock
    a.host.ui = prStudioWindowUi(window);
    // Attention (frame_host.h): the person sees this window while the app is active and unlocked (touchAttending); a
    // session that needs them, unseen, posts a notification, and a tap on it shows that AI's tab. The first post asks
    // the person's permission, once.
    a.host.attending = [&a] {
        return a.window != nullptr && a.iosLock != nullptr &&
            touchAttending(prAppLifecycle(prStudioWindowApp(a.window)) == PrAppLifecycle_Active, a.iosLock->drawsContent());
    };
    notificationsStart([wake = a.wakeApp] {
        if (PrApp* app = wake->load()) prAppWake(app);
    });
    a.host.notify = [](const FrameHost::Notice& n) { postNotification(n.session, n.title, n.body, n.sound, n.whenActive); };
    a.host.withdrawNotice = [](sync::SessionId session) { withdrawNotification(session); };
    a.view.copy = [&a](const std::string& text) {
        return a.window && prAppDataWriteText(prStudioWindowApp(a.window), kPrAppDataSourceClipboard,
            {text.data(), text.size()}) == PrStatus_Ok;
    };
    // The sprint tab's page, the board at the address the server sends (board.h offer): this build looks none up.
    if (a.linked) {
        PraxBoard::Desc board;
        board.kit = prStudioWindowKit(window);
        board.fonts = a.fonts;
        board.app = prStudioWindowApp(window);
        board.window = prStudioWindowAppWindow(window);
        if (!a.home.empty()) board.storageDirectory = a.home + "/dashboard-storage";
        board.initialExtent = {1000, 780};
        board.open = openWhileUnlocked(*a.lock, a.urls->handle(), logLine);
        a.board = std::make_unique<PraxBoard>(board);
        a.board->setTouchPans(true);
        a.view.board = a.board.get();
        a.host.board = a.board.get();
        a.terminals = std::make_unique<RemoteTerminals>(prStudioWindowApp(window), a.fonts, windowToken());
        a.terminals->setLink(a.link.get());
        a.terminals->setKit(prStudioWindowKit(window));
        a.view.terminals = a.terminals.get();
        a.view.newTerminalButton = true;
    }
    PrAppDisplayInfo info{};
    a.hitch.setRefreshRate(prAppDisplays(prStudioWindowApp(window), &info, 1) != 0 ? double(info.refreshRate) : 0);
    return true;
}

void closeWindow(void* context, PrStudioWindow*, PrStatus) {
    App& a = appOf(context);
    keepNow(a);
    a.frameTrace.flush();
    stopLock(a);
    notificationsStart({});
    a.window = nullptr;
    a.wakeApp->store(nullptr);
    a.view.openLink = nullptr;
    a.view.copy = nullptr;
    a.host.signIn.openUrl = nullptr;
    a.host.ui = nullptr;
    a.host.board = nullptr;
    a.view.board = nullptr;
    a.board.reset();
    a.view.terminals = nullptr;
    a.terminals.reset();
    a.urls.reset();
}

// The kit's own palette, so that Studio keeps the window's theme (main.cpp palette says why).
void palette(void*, PrStudioWindow* window, const PrAppUserPreferences*, PrKitPalette* out) {
    *out = prStudioWindowKit(window)->theme.palette;
}

// How much of the viewport's foot the on-screen keyboard covers: the viewport is the frame less its safe area
// (studio_window.h PrStudioWindowBuildFn), and the keyboard's rect is in the frame's coordinates, empty when it is
// hidden.
void beginFrame(void* context, PrStudioWindow* window, const PrAppFrame* f) {
    App& a = appOf(context);
    updateLocalCalendar(a.view.calendar);
    a.hitch.begin();
    a.safeArea = f->safeArea;
    a.keyboardRoom = roomAboveKeyboard(f->extent, f->safeArea, f->keyboard);
    // A tablet's prompt and column stand ui_style.tablet_edge from its sides (promptWidthFor, by View::idiom). On an
    // iPad and an iPhone alike the AI's replies and the person's messages take the column's whole width, where a desktop
    // holds them to two thirds (View::fullWidthMessages; ui_flags.mobile_full_width_replies). Glenn, 2026-12-02: "Both
    // limits collapse when we are on smaller platforms like ipad and phone."
    a.view.fullWidthMessages = a.view.windowApp.surface.flags.mobile_full_width_replies;
    a.view.dialogsAtTop = a.view.windowApp.surface.flags.mobile_top_dialogs;
    a.view.tapEndsEditing = a.view.windowApp.surface.flags.mobile_tap_ends_editing;
    // The cover comes off once the frame before this one, drawn since the app came back, has been presented.
    a.iosLock->frameBegins();
    // The authenticator's answers, then the time: the frame draws the lock screen unless the lock is unlocked now.
    a.iosLock->notices(a.lockInbox->mail.take(), f->time);
    a.iosLock->tick(f->time);
    syncLockScreen(a);
    // A tap on a notification (platform.h) opened the app: that AI's tab, shown.
    for (const std::uint64_t session : takeNotificationClicks()) a.host.showSession(session);
    a.host.beginFrame(prStudioWindowKit(window), a.fonts, f->time, f->display);
    // Nothing of nexus is heard while it is locked, as nothing of it is seen (docs/ios.md, The lock): as the lock
    // comes on, the voice stops listening and speaking, and its turn waits until the unlock.
    if (a.voice) {
        const bool live = a.iosLock->drawsContent();
        if (a.voiceLive && !live) a.voice->silence();
        a.voiceLive = live;
        if (live) a.voice->frame(f->time);
    }
}

bool event(void* context, PrStudioWindow*, const PrAppEvent* e) {
    auto& a = appOf(context);
    // The person's input reaches nexus only while it is unlocked (ClientLock::input, which also restarts the idle
    // time). Locked, only the lock screen takes it (FrameHost::event with View::lockScreen): nothing is queued for
    // later.
    if (isInputEvent(*e) && a.iosLock->drawsContent() && !a.iosLock->input(e->time, resetsIdle(*e))) {
        syncLockScreen(a);   // the idle timeout locked it at this input, which is dropped
        return true;
    }
    if (e->kind == PrAppEventKind_KeyDown || e->kind == PrAppEventKind_Text || e->kind == PrAppEventKind_PointerDown)
        a.view.lastInput = e->time;
    return a.host.event(*e);
}

// The window above the on-screen keyboard: while it shows, the window is laid out in the part of the viewport it leaves,
// so that the prompt and the transcript's end stay in sight, as a desktop window shorter by that much would. The
// content starts at the safe area's top (Prax's Studio window pads its panel to it), so the part is the room from there
// to the keyboard's top. Without a keyboard it is the viewport less its safe area: `extent` is the whole frame's, and a
// box that tall ran past the screen's foot by the safe area's top and bottom. It is built in the same box with the
// keyboard and without it (FrameHost::buildAbove).
void build(void* context, PrStudioWindow* window, PrLayoutNode root, PrVec2 extent) {
    App& a = appOf(context);
    a.view.menuShown = false;
    a.host.buildAbove(prStudioWindowKit(window), root, contentBox(extent, a.safeArea, a.keyboardRoom));
}

// The frame is laid out, and Prax will raise or lower the keyboard by what it edits once it is drawn. A frame that starts
// editing text lets the view go as the first responder first, so the keyboard rises with its keys (keyboard_start.h).
bool laidOut(void* context, PrStudioWindow* window) {
    App& a = appOf(context);
    // A finger's drag pans (Prax's touch pans: Scroll events with UIKit's coast, which the transcript and the
    // Dashboard scroll by; scroll_glide.h pan), unless the phone's list of AIs shows, which a finger scrolls itself.
    prUiSetTouchPans(prStudioWindowUi(window), a.view.touchPans());
    if (a.textInput.frameEnds(prUiOutput(prStudioWindowUi(window)).hasTextInput) == KeyboardStart::Present) {
        PrSurface surface{};
        if (praxAppWindowSurface(prStudioWindowAppWindow(window), &surface) == PrStatus_Ok)
            releaseFirstResponder(surface);
    }
    return windowWantsFrame(a.view);
}

void trace(void* context, const PrStudioWindowFrameTimes* t) {
    App& a = appOf(context);
    if (a.view.windowApp.surface.flags.performance_recording)
        a.frameTrace.record(prTimeSystemToUnixMilliseconds(prTimeSystemNow()), prTimeMonotonicMilliseconds(),
            {t->total, t->wait, t->build, t->scene, t->play, t->render, t->gap, t->inputWait, t->extent.x, t->extent.y});
    HitchDetector& hitch = a.hitch;
    if (hitch.inFrame()) {
        hitch.add(Phase::Layout, t->build);
        hitch.add(Phase::Draw, t->scene + t->play);
        hitch.add(Phase::Present, t->render);
        hitch.end();
    }
}

// The client home's files, as the desktop window reads and keeps them (main.cpp): the applied client policy
// (policy.bundle.json, docs/policy.md), the AIs' saved order, the tab layout, the selected tab and the text scale.
void keepHome(App& a, const std::string& home) {
    static StoreWriter writer;
    a.writer = &writer;
    static TabOrderStore order;
    static TabOrderStore selection;
    static TabOrderStore scale;
    static TabOrderStore hideStore;
    static TabOrderStore layoutStore;
    if (home.empty()) return;
    const auto traceStore = writer.wrap(frameTraceStore(home + "/performance.jsonl"));
    a.frameTrace.write = [traceStore](const std::string& batch) { std::string why; traceStore.write(batch, &why); };
    a.view.application->watch(home + "/policy.bundle.json");
    order = writer.wrap(fileTabOrderStore());
    selection = writer.wrap(fileSelectedTabStore());
    scale = writer.wrap(fileTextScaleStore());
    hideStore = writer.wrap(fileHideModeStore());
    layoutStore = writer.wrap(fileLayoutStore());
    a.keptDrafts = writer.wrap(fileKeptDraftsStore());
    a.composerStore = writer.wrap(fileComposerStore());
    std::string warning;
    std::vector<std::string> savedOrder = loadTabOrderNames(order, &warning);
    if (!warning.empty()) std::fprintf(stderr, "nexus: %s\n", warning.c_str());

    SavedLayout savedLayout;
    bool haveLayout = false;
    bool layoutReadable = true;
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
    a.host.layout = TabLayout(std::move(savedLayout));
    a.host.layoutStore = layoutReadable ? &layoutStore : nullptr;
    a.view.restoreTabLayout = [&a] {
        if (!a.view.windowApp.layoutGeneration) return;
        a.host.groupPolicyReady = true;
        a.host.restoreLayout();
    };

    SavedTab savedTab;
    bool savedSelection = haveLayout && !a.host.layout.saved().selected.empty();
    if (!haveLayout) {
        warning.clear();
        savedTab = loadSavedTab(selection, &warning, &savedSelection);
        if (!warning.empty()) std::fprintf(stderr, "nexus: %s\n", warning.c_str());
    }
    // The strip as it starts; keepServer makes it again with the drafts kept for the server, once that is known.
    const bool waitForSaved = savedTab.kind == TabKind::AI;
    a.savedOrder = savedOrder;
    a.savedAI = waitForSaved ? savedTab.name : std::string();
    a.chose = savedSelection && !waitForSaved;
    a.host.strip = sync::AIStrip(std::move(savedOrder), a.savedAI, {});
    if (a.chose) a.host.strip.personSelected();
    a.view.moved = [&a] {
        if (!a.host.strip.taken()) return;
        std::string why;
        if (!saveTabOrder(order, *a.model, &why)) std::fprintf(stderr, "nexus: %s\n", why.c_str());
    };
    a.host.keep = true;
    a.host.selectionStore = &selection;
    a.view.selected = [&a] {
        a.chose = true;
        a.host.personSelected();
    };
    warning.clear();
    a.view.askedTextSteps = loadTextScale(scale, -a.view.windowApp.surface.ui.stepsDown(), a.view.windowApp.surface.ui.stepsUp(), &warning,
        a.view.windowApp.surface.ui.defaultSteps(true));
    if (!warning.empty()) std::fprintf(stderr, "nexus: %s\n", warning.c_str());
    a.view.scaled = [&a] {
        std::string why;
        if (!saveTextScale(scale, a.look.textSteps, &why)) std::fprintf(stderr, "nexus: %s\n", why.c_str());
    };
    // Hide mode (docs/policy.md "Hide mode"): on unless the person last turned it off, each change saved.
    warning.clear();
    a.view.hideMode = loadHideMode(hideStore, &warning);
    if (!warning.empty()) std::fprintf(stderr, "nexus: %s\n", warning.c_str());
    a.view.hideModeChanged = [&a] {
        std::string why;
        if (!saveHideMode(hideStore, a.view.hideMode, &why)) std::fprintf(stderr, "nexus: %s\n", why.c_str());
    };
}

// The microphone's speech, with a recorded file in place of the microphone: the same on-device recognizer, permission
// and synthesizer (speech.h), for trying voice where there is no microphone (the simulator).
class FileSpeech final : public voice::Speech {
public:
    FileSpeech(voice::SpeechInbox& inbox, std::string path)
        : inbox_(inbox), path_(std::move(path)), apple_(voice::makeAppleSpeech(inbox)) {}
    void askPermission() override { apple_->askPermission(); }
    void startListening() override { voice::recognizeFile(inbox_, path_); }
    void stopListening() override {}
    void speak(std::string_view text) override { apple_->speak(text); }
    void stopSpeaking() override { apple_->stopSpeaking(); }

private:
    voice::SpeechInbox& inbox_;
    std::string path_;
    std::unique_ptr<voice::Speech> apple_;
};

// --recognize: asks for speech recognition, recognizes the file on the device, and prints what it heard and where the
// matcher sends it among `ais` (comma separated). Exits 0 with a final transcript, 1 with the reason it failed.
int recognizeAndRoute(const char* path, std::string_view ais) {
    std::vector<voice::SpokenAI> list;
    for (std::size_t at = 0; at <= ais.size();) {
        const auto comma = std::min(ais.find(',', at), ais.size());
        if (comma > at) list.push_back({std::string(ais.substr(at, comma - at)), {}});
        at = comma + 1;
    }
    voice::SpeechInbox inbox;
    auto speech = voice::makeAppleSpeech(inbox);
    speech->askPermission();
    bool asked = false;
    const double deadline = double(prTimeMonotonicMilliseconds()) + 90000;
    while (double(prTimeMonotonicMilliseconds()) < deadline) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, true); // the OS's answers come on the main queue
        for (const auto& event : inbox.drain()) {
            switch (event.kind) {
                case voice::SpeechEvent::Kind::Permission:
                    if (!event.ok && event.text.find("microphone") == std::string::npos) {
                        std::printf("refused: %s\n", event.text.c_str());
                        return 1;
                    }
                    if (!asked) voice::recognizeFile(inbox, path); // a file needs no microphone
                    asked = true;
                    break;
                case voice::SpeechEvent::Kind::Heard:
                    if (!event.ok) {
                        std::printf("partial: %s\n", event.text.c_str());
                        break;
                    }
                    {
                        std::printf("heard: %s\n", event.text.c_str());
                        const auto r = voice::route(event.text, list);
                        const char* how = r.route == voice::Route::Named ? "named" :
                                          r.route == voice::Route::Ambiguous ? "ambiguous" : "current";
                        std::printf("route: %s %s | %s\n", how, r.aiName.c_str(), r.prompt.c_str());
                        std::fflush(stdout);
                        return 0;
                    }
                case voice::SpeechEvent::Kind::Failed:
                    std::printf("failed: %s\n", event.text.c_str());
                    return 1;
                case voice::SpeechEvent::Kind::Spoken: break;
            }
        }
        std::fflush(stdout);
    }
    std::printf("failed: no final transcript within 90 s\n");
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    const char* state = nullptr;
    const char* server = nullptr;
    const char* serverCommand = nullptr;
    const char* idiom = nullptr;
    const char* voiceFile = nullptr;
    const char* recognize = nullptr;
    const char* ais = "";
    bool hasTab = false;
    std::size_t tab = 0;
    int sshPort = 22;
    bool lost = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--state") == 0 && i + 1 < argc) {
            state = argv[++i];
        } else if (std::strcmp(argv[i], "--server") == 0 && i + 1 < argc) {
            server = argv[++i];
        } else if (std::strcmp(argv[i], "--server-command") == 0 && i + 1 < argc) {
            serverCommand = argv[++i];
        } else if (std::strcmp(argv[i], "--ssh-port") == 0 && i + 1 < argc) {
            if (!ios::parsePort(argv[++i], &sshPort)) {
                std::fprintf(stderr, "nexus: --ssh-port is a port from 1 to 65535, not `%s`\n", argv[i]);
                return 2;
            }
        } else if (std::strcmp(argv[i], "--lost") == 0) {
            lost = true;
        } else if (std::strcmp(argv[i], "--idiom") == 0 && i + 1 < argc &&
                   (std::strcmp(argv[i + 1], "phone") == 0 || std::strcmp(argv[i + 1], "pad") == 0)) {
            idiom = argv[++i];
        } else if (std::strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
            if (!ios::parseTabIndex(argv[++i], &tab)) {
                std::fprintf(stderr, "nexus: --tab takes a non-negative integer, not `%s`\n", argv[i]);
                return 2;
            }
            hasTab = true;
        } else if (std::strcmp(argv[i], "--voice-file") == 0 && i + 1 < argc) {
            voiceFile = argv[++i];
        } else if (std::strcmp(argv[i], "--recognize") == 0 && i + 1 < argc) {
            recognize = argv[++i];
        } else if (std::strcmp(argv[i], "--ais") == 0 && i + 1 < argc) {
            ais = argv[++i];
        } else {
            std::fprintf(stderr, "usage: nexus [--server USER@HOST [--ssh-port N] [--server-command WORDS] | "
                "--state FILE [--lost]] [--idiom phone|pad] [--tab N] [--voice-file AUDIO]\n"
                "       nexus --recognize AUDIO [--ais NAME,NAME]\n");
            return 2;
        }
    }
    if (recognize != nullptr) return recognizeAndRoute(recognize, ais);
    if ((lost && state == nullptr) || (state != nullptr && (server != nullptr || serverCommand != nullptr))) {
        std::fprintf(stderr, "nexus: --lost needs --state, and --state shows a file without --server or "
            "--server-command\n");
        return 2;
    }
    // --server-command, else the client config's server-command: the words the link runs in place of nexus-server new.
    std::vector<std::string> serverWords;
    {
        const std::string command = serverCommand != nullptr ? serverCommand : clientConfig().serverCommand;
        std::string why;
        if (!command.empty() && !link::serverCommandWords(command, &serverWords, &why)) {
            std::fprintf(stderr, "nexus: --server-command: %s\n", why.c_str());
            return 2;
        }
    }
    static Model model({});   // no dashboards and no AIs yet: both are the server's, as on the desktop
    App a;
    a.model = &model;
    a.view.model = &model;
    a.view.dialogsAtTop = true;
    a.view.tapEndsEditing = true;   // a tap outside the prompt lowers the keyboard (View::tapEndsEditing)     // the on-screen keyboard covers the lower part (View::dialogsAtTop)
    a.view.look = &a.look;
    a.host.model = &model;
    a.host.view = &a.view;
    a.host.hitch = &a.hitch;
    a.view.idiom = idiom != nullptr ? idiom : deviceIdiom();
    // Every `sounds` cue through the voice, as on the desktop (ui_sounds.h); quiet while locked (View::chirp).
    mixSoundsWithOthers();
    a.sounds.attach(a.view, [&a] { return a.host.soundScope(); });
    a.voice = std::make_unique<VoiceWindow>(model, a.view);
    a.voice->setSpeech(voiceFile != nullptr ? std::make_unique<FileSpeech>(a.voice->inbox(), voiceFile)
                                            : voice::makeAppleSpeech(a.voice->inbox()));
    if (state != nullptr) {
        sync::Sessions held;
        std::string why;
        if (!readStateAt(state, &held, &why) || !showHeldState(held, lost, 0, model, a.view, a.host, &why)) {
            std::fprintf(stderr, "nexus: %s\n", why.c_str());
            return 2;
        }
    }
    if (hasTab && model.select_tab(tab)) a.view.phoneMenu = false;
    // The link, unless the window shows a state file: to --server, the client config's server, or the server the
    // person gave the window (server_choice.h), which it asks for when none is kept.
    static AskedServer asked;
    if (state == nullptr) {
        std::string home;
        std::string why;
        if (!clientHome(&home, &why) || !makeClientHome(home, &why))
            std::fprintf(stderr, "nexus: %s\n", why.c_str());
        auto startLink = [&a, home, serverWords, sshPort](const std::string& serverHost) {
            link::InAppSshOptions ssh;
            ssh.dir = home;
            ssh.port = sshPort;
            if (const char* h = std::getenv("HOME"))
                ssh.publicCopy = std::string(h) + "/Documents/nexus-ssh-key.pub";
            link::ClientLink::Options options;
            options.bootstrap.host = serverHost;
            if (!serverWords.empty()) options.bootstrap.command = serverWords;
            options.run = link::inAppSsh(ssh);
            options.wake = [wake = a.wakeApp] {
                if (PrApp* app = wake->load())
                    prAppWake(app);
            };
            a.link = std::make_unique<link::ClientPort>(std::move(options));
            if (a.terminals) a.terminals->setLink(a.link.get());
            keepServer(a, serverHost);
            a.host.connect(a.link.get(), serverHost);
        };
        a.linked = true;
        a.home = home;
        keepHome(a, home);
        // A server named at launch is kept, when none is, for the next launch from the home screen.
        if (server != nullptr) {
            std::string warning;
            keepGivenServer(fileServerStore(home), server, true, &warning);
            if (!warning.empty()) std::fprintf(stderr, "nexus: %s\n", warning.c_str());
        }
        if (server != nullptr || clientConfig().serverSet) {
            startLink(server != nullptr ? std::string(server) : clientConfig().serverHost);
        } else {
            asked.store = fileServerStore(home);
            asked.kept = loadServerAddress(asked.store, true, &why);
            if (!why.empty()) std::fprintf(stderr, "nexus: %s\n", why.c_str());
            asked.start = startLink;
            a.view.serverChoice = &asked;
            if (asked.kept.empty()) {
                asked.open = true;
            } else {
                asked.linked = true;
                startLink(asked.kept);
            }
        }
    }

    // The client lock, locked from the start: the first frame is the lock screen's (client_lock.h). The idle timeout is
    // the client policy's (window_app.h lockIdleSeconds).
    {
        std::string why;
        const double idle = lockIdleSeconds(*a.view.application, why);
        if (!why.empty()) std::fprintf(stderr, "nexus: %s\n", why.c_str());
        a.lock = std::make_unique<ClientLock>(idle);
        a.authenticator = systemLockAuthenticator();
        a.lockWords = a.view.windowApp.surface.words;
        a.lockMethod = a.authenticator->method(a.lockWords);
        a.view.lockScreen = View::LockScreen{lockTitle(a.lock->state(), a.lockWords),
            lockMessage(a.lock->state(), a.lock->reason(), a.lockMethod, {}, kLockInput, a.lockWords)};
    }

    a.fonts = prFontSetCreate(nullptr);
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    prFontSetSetSystem(a.fonts, system);
    prFontSetSetDefaultFamily(a.fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));

    PrStudioWindowDesc window{
        .title = "nexus",
        .extent = {1000, 780},
        .role = PrAppWindowRole(PrAppWindowRole_Normal),
        .backdrop = PrAppWindowBackdrop(PrAppWindowBackdrop_Opaque),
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
    options.windowModel = PrAppWindowModel_Single;
    PrStudioAppDesc desc{.fonts = a.fonts, .options = &options, .window = &window,
        .lastWindow = PrStudioAppLastWindow_Stop, .event = appEvent, .context = &a};
    const PrStatus status = prStudioAppRun(&desc);
    if (status != PrStatus_Ok)
        std::fprintf(stderr, "nexus: the window could not open or the run could not start (status %d)\n", int(status));
    if (a.link) a.link->close();
    prFontSetDestroy(a.fonts);
    if (system != nullptr) prFontSystemDestroy(system);
    return status == PrStatus_Ok ? 0 : 1;
}
