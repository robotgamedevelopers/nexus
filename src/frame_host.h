// What the window does around the view each frame, apart from the overlay: shared by the app (main.cpp, as a Prax
// Studio window's callbacks) and the frame-budget test (tests/window/test_frames.cpp), so that the test drives the code
// the app runs.
//
// At a frame's start: the terminals' labels from what their poller last read, the window's kept preferences handed to
// their writer when they changed, the server's latest state into the model, a new text scale, and the sprint tab's
// page. Then the rounds build the view (view.h). Events go to the sprint tab's page when it shows. Each of these is a
// phase of the frame for the hitch detector (hitch.h).
//
// Nothing here waits: the link has a thread of its own (link/client.h), the terminals start, stop and are read on
// threads of theirs (terminals.h), the board's page runs on one of its own (board.h), and the preferences are written
// by a writer thread (tab_order.h asyncStore). The client runs at 120 Hz with an 8.3 ms budget (AGENTS.md).

#pragma once

#include "signin_forward.h"
#include <atomic>
#include <future>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pr/app.h"
#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/ui.h"

#include "attachments.h"
#include "build_parts.h"
#if NEXUS_PROCESSES
#include "command.h"
#endif
#include "hitch.h"
#include "link_port.h"
#include "model.h"
#include "sync/actions.h"
#include "sync/attention.h"
#include "sync/client.h"
#include "sync/disconnected.h"
#include "sync/ai_strip.h"
#include "sync/hub.h"
#include "sync/mirror.h"
#include "sync/tab_sessions.h"
#include "signin_gate.h"
#include "sync/sessions.h"
#include "sync/signin.h"
#include "sync/sign_in_notices.h"
#include "tab_order.h"
#include "view.h"

namespace nexus {

class PraxTerminals;
class PraxBoard;

// Text from outside (a name the server sent that is not an AI's, the host given), as a log line can hold it: every
// byte below 0x20, 0x7f and above, and the backslash as \xNN, the rest as it is; at most 80 bytes, cut between two
// characters, never inside an escape, then "...".
std::string loggable(std::string_view text);

class LinkSignIn;

// The secret dialog over the link (view.h Secrets, docs/secrets.md): the requests come in the server's state, and the
// dialog shows the oldest the window has not answered (sync/secrets.h SecretPrompt). Before them, the sign-in code this
// window's flow waits for (LinkSignIn::codeAsk): the same masked field, its value sent to the sign-in alone. The value is held in the prompt
// alone while it is typed, then in the one action that carries it to the server, which the link's thread hands to mosh
// and which is wiped once the server has acknowledged it. Nothing here waits: submit and cancel hand the action to the
// port.
class LinkSignIn;

class LinkSecrets : public Secrets {
public:
    LinkPort* port = nullptr;
    sync::SecretPrompt prompt;
    LinkSignIn* signIn = nullptr;       // its code ask, when it has one, shows first
    const UiText* words = nullptr;      // the profile's words (ui_text vault_*, sign_in_code_*); unset: the shipped ones
    const UiText& text() const {
        static const UiText shipped;
        return words != nullptr ? *words : shipped;
    }

    struct Binding {
        sync::SessionId session{};
        std::string ai, account;
        bool operator==(const Binding&) const = default;
    };
    std::function<Binding()> activeVault;
    bool openVault(std::string_view action, std::string_view name) override;
    void closeVault();
    void lock() { closeVault(); prompt.lost(); }
    const SecretAsk* showing() override;
    std::string_view typed() override;
    void type(std::string_view text) override;
    void submit() override;
    void cancel() override;

    // The bit a code ask's SecretAsk::id carries, so that it never equals a secret request's id (the dialog opens afresh
    // on a new id).
    static constexpr std::uint64_t kCodeAsk = std::uint64_t{1} << 63;

private:
    SecretAsk vault_;
    Binding binding_;
    sync::SecretValue vaultValue_;
    std::string operation_, vaultName_;
    std::uint64_t generation_ = 0;
    void fetchVault();
    SecretAsk shown_;
    bool code_ = false;                 // what showing() last gave is the sign-in code's ask
};

// In-app sign-in over the link (docs/secrets.md "Sign-in"): the server offers each account that needs signing in, and a
// window that is shown claims one (sync/signin.h SignInOpener); the server then hands that window alone the process's
// URL, which it opens in the browser (`openUrl`, main.cpp: Prax's prAppOpenUrl). When the server runs on another
// machine, the window first opens its gate (signin_gate.h) on the redirect's port, and sends up the one callback it
// takes. The URL and the callback's query pass only through here, the gate and the actions that carry them: nothing is
// logged, drawn or kept. One step a frame; nothing waits.
class LinkSignIn {
public:
    LinkPort* port = nullptr;
    const UiText* words = nullptr;      // the profile's words (ui_text sign_in_*); unset: the shipped ones
    const UiText& text() const {
        static const UiText shipped;
        return words != nullptr ? *words : shipped;
    }
    sync::SignInOpener opener;          // its claim token, random per launch (connect)
    std::string serverArg;              // where the window reaches the server (--server)
    std::string local;                  // this machine's host name, for sync::sameMachine
    bool loopback = false;              // established by the transport, independent of names in server offers
    std::optional<std::string> activeAccount; // roster-aware windows claim only on explicit input
    std::function<void(const std::string& url)> openUrl;    // empty: nothing is opened (the frame test)
    // The email to ask Claude's page for before it authorizes, for a sign-in of this account that should choose its
    // account first (FrameHost::chooseAccountFirst); empty or unset: the address is opened as the server gave it.
    std::function<std::string(const std::string& account)> chooseAccount;
    // The address the browser is sent to for a sign-in of `account`: the offered one, or its choose-the-account form.
    std::string browserUrl(const std::string& provider, const std::string& account, const std::string& url) const {
        if (provider != "claude" || !chooseAccount) return url;
        const std::string email = chooseAccount(account);
        return email.empty() ? url : sync::claudeChooseAccountUrl(url, email);
    }
    std::function<void()> wake;         // post an app wake when the browser callback arrives, even while hidden
    // Where the gate comes from: a test seam; empty: a SignInGate.
    std::function<std::unique_ptr<SignInGate>(const sync::SignInTarget&)> openGate;
    std::map<std::string, sync::SessionId> claimSessions;
    std::string problemAccount;
    bool ownsActiveSession(const std::string& account) const {
        const auto found = claimSessions.find(account);
        return found == claimSessions.end() || (activeTab && found->second == activeTab().first);
    }
    std::string problem;                // the last gate's failure, for the view's problem line; cleared when shown
    // The active tab's session and account, for the code ask (empty account: no account tab). Unset: none.
    std::function<std::pair<sync::SessionId, std::string>()> activeTab;

    // The state's offers as the link last brought them, or the link lost.
    // A code this window sent that the server answered while its flow still asks for one was refused (a code taken
    // clears code_wanted in the very state that acknowledges it): the ask opens again, so the person can paste again.
    void received(const sync::Sessions& state);
    void lost();
    std::function<std::unique_ptr<SignInForward>(const std::string&, std::uint16_t, bool, std::function<void()>)> forwardPage;
    bool canOpenPage(std::string_view provider) const {
        return loopback || (forwardPage && (provider == "codex" || provider == "antigravity"));
    }
    // What a claim says of this window (Action::offMachine): its browser cannot reach a page on the server's loopback,
    // so a Codex flow it starts runs Codex's device flow (models/SignInPaste.tla DeviceOff, SaysOff).
    bool offMachine(std::string_view provider) const {
        return sync::usesLocalSignInPage(provider) && !canOpenPage(provider);
    }
    // The overlay was shown: the window may claim one flow.
    void shown() { opener.shown(); }
    // The client lock locked the window (client_lock.h): the claim a show allowed is taken back, and no step runs (no
    // claim, no URL opened, no callback sent up) until it is unlocked; the owner's next show allows one again.
    void lock() { locked = true; opener.hidden(); forwards_.clear(); wipeCode(); }
    void unlock() { locked = false; }
    bool locked = false;
    // One step: the gate's callback up, a gate gone with its flow closed, then the opener's next claim or open. None
    // while locked.
    void step();
    // Deliberate sign-in input: finish a received callback first, otherwise decline a different account's page.
    void choose(const std::string& account);
    // Reopen an owned page on explicit retry. A page not opened yet is handled by step().
    std::string reopen(const sync::SignInOffer& offer);
    bool gateOpen() const { return gate_ != nullptr; }

    // The paste of a vendor's code (sync/signin.h signsInByPastedCode; models/SignInPaste.tla Paste): the offer this
    // window holds and has opened, for the active tab's account, whose process waits for the code, and which this
    // window has not answered or put away; null for none. The person pastes the code into the masked field (LinkSecrets
    // shows it); Enter sends it once, up this link alone, with the tab's session, and wipes the field; Escape puts the
    // ask away until Sign in is pressed again in the tab (askCodeAgain). The code is never drawn, logged or kept.
    const sync::SignInOffer* codeAsk() const;
    const sync::SecretValue& typedCode() const { return typed_; }
    void typeCode(std::string_view text);
    void submitCode();
    void dismissCode();
    void askCodeAgain(std::uint64_t id);
    bool codeSent(std::uint64_t id) const { return codeSent_.contains(id); }
    // The provider of the flow a code was sent for from here; empty for none.
    std::string codeProvider(std::uint64_t id) const {
        const auto it = codeProvider_.find(id);
        return it == codeProvider_.end() ? std::string() : it->second;
    }
    // The harness's name as the window says it ("Claude", "Antigravity"; else the provider as it is).
    static std::string providerName(const std::string& provider);
    // What a window off the server's machine says once it opened a device flow's vendor page: the code to enter there.
    static std::string deviceNotice(const std::string& provider, const sync::SecretValue& page);
    // What the tab says when a code it sent did not finish the sign-in: the harness by its name, and whose sign-in page
    // a click on the account opens fresh (Claude's own; Google's for Antigravity, whose login is a Google account's;
    // else the harness's own, by its name).
    static std::string codeNotTakenNotice(const std::string& provider);

private:
    void pollGate();
    void wipeCode();
    sync::SecretValue typed_;
    std::uint64_t typedFor_ = 0;        // the flow the field's text was typed for
    std::map<std::uint64_t, std::uint64_t> codeSent_;   // flow -> the action that sent its code; asked again only
                                                        // after the server refused it (received)
    std::set<std::uint64_t> codePutAway_;
    std::map<std::uint64_t, std::string> codeProvider_;
    void pollForward();
    struct ForwardedPage {
        std::unique_ptr<SignInForward> connection;
        sync::SecretValue pendingUrl;
        bool acknowledged = false;
    };
    std::map<std::uint64_t, ForwardedPage> forwards_;
    // Device flows (grok, muse) this window holds from another machine and has said it waits for their vendor's page
    // on: said once per flow, since the problem line is cleared when shown.
    std::set<std::uint64_t> deviceWaitSaid_;
    std::unique_ptr<SignInGate> gate_;
    std::uint64_t gateFlow_ = 0;
};

// The client lock's input gate (FrameHost::event, View::lockScreen). isInputEvent: the person's input (pointer, scroll,
// keys, text, paste, composition, drag and drop), as against the window's and the app's own events. lockScreenTakes:
// the input a locked window lets through to its lock screen: the pointer, and Return and Escape with no modifier.
// resetsIdle: the person's deliberate input, which starts the lock's idle time again (a key, text, a press, a scroll, a
// paste, a drop); a pointer passing over the window, a drag passing over it, a gesture or a touch on the trackpad does
// not, so that nothing but the person's act keeps the window unlocked.
bool isInputEvent(const PrAppEvent& e);
bool lockScreenTakes(const PrAppEvent& e);
bool resetsIdle(const PrAppEvent& e);
// A modifier key pressed alone (Shift, Control, Option, Command, Caps Lock, Fn): no action of the person's by itself.
inline bool isModifierKey(PrAppKey key) {
    return key == PrAppKey_Shift || key == PrAppKey_Control || key == PrAppKey_Alt || key == PrAppKey_Meta ||
           key == PrAppKey_CapsLock || key == PrAppKey_Fn;
}

// A key on its way to a focused text field (the prompt, the find bar, a dialog's field, a native tab's text area),
// read as mac mode has it on a PC keyboard (edit_keys.h editKey, ui_flags.mac_mode): passed on as it came (false),
// pushed to `ui` with the modifiers its key position means, or dropped (true). Window shortcuts, and in the prompt the
// ui_keys it captures itself, always pass as they came, so they route as on macOS. FrameHost::event's last step, and
// what a test that pushes keys straight to the tree runs first, as the window does.
bool editKeyTaken(const View& view, PrUi* ui, const PrAppEvent& e);

inline constexpr size_t kMaxAttachmentBytes = 32 * 1024 * 1024;
inline constexpr size_t kMaxAttachmentsHeld = 4 * kMaxAttachmentBytes;
// The attachment reads that run at once (FrameHost::loadAttachment); the rest wait their turn, in paste order.
inline constexpr size_t kAttachmentReaders = 4;

// A load of an attachment's bytes, run off the frame thread (FrameHost::loadAttachment): the bytes, or empty with
// `error` set to what went wrong and what to do.
using AttachmentLoad = std::function<std::string(std::string* error)>;

// The window's app, for a thread that may outlive the window to wake it (uploadWake): shared, and null once the window
// has closed. A wake holds it by value, never the App that owns it, so a job that ends after the App is gone (an
// attachment read at quit: startRead's thread is detached) wakes nothing.
using AppHandle = std::shared_ptr<std::atomic<PrApp*>>;
inline std::function<void()> appWake(AppHandle app) {
    return [app = std::move(app)] {
        if (PrApp* window = app->load()) prAppWake(window);
    };
}

struct FrameHost {
    // Omit only for an AI-wide stop. Archiving one session leaves siblings intact.
    void cancelUploads(const std::string& ai, sync::SessionId only = 0);
    bool uploadCleanupPending() const { return !parked_.empty() || !discards_.empty(); }
    void finishUpload(); // also runs on wake when the overlay is hidden
    std::function<void()> uploadWake;   // any thread: a frame soon, or pollBackground while the overlay is hidden
    // A paste of this many bytes or more becomes an attachment (pasted.txt) above the prompt; less goes into the
    // draft as text, at once.
    size_t pastePreviewBytes = 4096;

    // The prompt's pending attachments (attachments.h, models/PromptAttachments.tla): a paste that becomes a file is
    // listed above the prompt's text at once, loading, and its bytes are read, converted and checked off the frame
    // thread; the frame takes each result in (pollAttachments) and its attachment turns ready or failed. Enter and
    // Command-Enter send the ready ones with the text; the loading and failed ones stay for the next message.
    //
    // beginAttachment lists a loading attachment named `name` in the active tab and returns its id, or 0, the problem
    // line saying why, when nothing may be staged: the window locked, no prompt to attach to, the secret dialog up, a
    // name that cannot be a file's, or a build that cannot upload. `reserve` is the most its load can bring (its file's
    // size, or 32 MiB when that is not known): the 128 MiB budget counts it from here, and an attachment that would go
    // past it is listed failed at once (PromptAttachments::begin). loadAttachment queues `load`, to run through
    // attachmentLoader when one of the kAttachmentReaders is free, and hands its result to the frame; failAttachment
    // ends a load that could not start.
    std::uint64_t beginAttachment(std::string name, std::size_t reserve = kMaxAttachmentBytes);
    void loadAttachment(std::uint64_t id, AttachmentLoad load);
    void failAttachment(std::uint64_t id, std::string why);
    // The bytes already in hand (a clipboard file, a large text): begin, then a load that only checks them.
    bool stageFile(std::string name, std::string bytes);
    // The person removes an attachment (its chip clicked, or the remove key at the prompt's start).
    void removeAttachment(std::uint64_t id);
    // The loads that ended taken in, the lock followed (a lock cancels the loads; nothing is staged while it is up),
    // and the attachments of tabs that went let go. Never waits. Runs in pollBackground.
    void pollAttachments();
    const PromptAttachments& attachments() const { return attachments_; }
    // Runs a load's job, and a send's upload, off the frame thread. Unset: a thread of its own for each load, and the
    // upload's worker. A test sets one that keeps the jobs and runs them when it chooses.
    std::function<void(std::function<void()>)> attachmentLoader;
#if NEXUS_PROCESSES
    // Runs the upload of a send's attachments (ssh running nexus-receive on the server). Unset: runCommandWithInput. A
    // test sets one that answers as nexus-receive does, with no process.
    std::function<CommandResult(const Command&, int, std::string_view)> uploadCommand;
#endif

    Model* model = nullptr;
    View* view = nullptr;
    PraxTerminals* terminals = nullptr;     // while the window is open
    PraxBoard* board = nullptr;             // while the window is open
    HitchDetector* hitch = nullptr;         // the window's; null measures nothing

    // Kept across launches (tab_order.h): with `keep`, the terminal tabs and the selected tab are saved when they
    // change. The stores' writes never wait (tab_order.h asyncStore).
    bool keep = false;
    const TabOrderStore* terminalStore = nullptr;
    const TabOrderStore* selectionStore = nullptr;
    std::string savedTerminals;         // the text last handed to each store, so that only a change is written
    std::string savedSelection;
    const TabOrderStore* layoutStore = nullptr;
    TabLayout layout;
    bool groupPolicyReady = false;
    bool rosterKnown = false;
    void restoreLayout();
    std::uint64_t savedLayoutRevision = ~std::uint64_t{};
    std::size_t savedLayoutFocus = ~std::size_t{};

    // The AI tabs are the server's (AGENTS.md "AI tabs"): each state the link brings while connected whose
    // AIs changed sets them (sync/ai_strip.h), new ones in the saved order, and a session is ensured with each
    // AI as its tab is added. A saved AI's tab is selected when it arrives, unless the person chose a tab first
    // (personSelected); the selection is not saved while it waits, nor the AIs' order before the AIs arrive.
    // A removed AI's draft is kept by name, and given back when an AI of that name has a tab again; each such
    // change is made in `keptStore` for this window's server, `host` (with `keep`, and unless its file did not read or
    // the host cannot key a draft: tab_order.h KeptChange, keptServer).
    sync::AIStrip strip;
    const KeptDraftsStore* keptStore = nullptr;
    // Every AI tab's held message and draft, kept across launches (tab_order.h ComposerKeeper): given back as each AI's
    // tab arrives, and each change saved in `composerStore` for this window's server, `host` (with `keep`, and unless
    // its file did not read or the host cannot key an entry).
    ComposerKeeper composers;
    const ComposerStore* composerStore = nullptr;
    void keepComposers();
    // A tab chosen by the person (view.h selected): the saved selection no longer waits for the AIs.
    void personSelected();

    // With a server (main.cpp --server, or a state file).
    LinkPort* link = nullptr;
    std::string host;
    // The server runs on this machine and is reached with no ssh (main.cpp: no server named): an upload runs
    // nexus-receive here too.
    bool localServer = false;
    // Windows: the wsl.exe the link runs its relay through (main.cpp). An upload runs nexus-receive inside WSL2 through
    // it, as the link reaches the server (command.h receiveCommand); empty elsewhere.
    std::string wsl;
    sync::Mirror mirror;
    sync::LinkPhase phase = sync::LinkPhase::Connecting;
    std::uint64_t heardMsAgo = 0;
    // The "Disconnected" card (sync/disconnected.h): stepped once a frame from the link's state, once this window has
    // heard its server (before that, the launch's own line says the link is on its way). View::disconnected is its
    // shown().
    sync::DisconnectNotice disconnect;
    bool heardOnce = false;
    LinkSecrets secrets;                // the secret dialog, from connect()
    LinkSignIn signIn;                  // in-app sign-in, from connect(); main.cpp sets its openUrl

    // Shows the server's sessions through `port`: the prompt waits for the server, Enter and Command-Enter send and
    // queue to the session the tab shows, Command-Escape stops it, the AI tabs follow the server's AIs, a
    // session is ensured with each, and the server's secret requests are asked in the secret dialog.
    void connect(LinkPort* port, const std::string& serverHost);
    // Shows `state` as the window holds it once the server is heard, or with `lost` once it has lost the server.
    void showState(const sync::Sessions& state, bool lost);

    // The frame's start, before its rounds.
    void beginFrame(PrKit* kit, PrFontSet* fonts, double time, const PrAppDisplay& display);
    // An event before the window's tree sees it: true if the host took it. The sprint tab's page takes the events it is
    // routed. Text typed or pasted into the prompt past its room (view.h promptRoom: kPromptBytes less the draft, plus
    // the selection it replaces) is cut to fit and pushed to `ui` in one event in its place, the transcript saying how
    // much was left out (View::cut). A key for a focused text field goes on as mac mode has it (editKeyTaken).
    bool event(const PrAppEvent& e);
    // The input the "Disconnected" card lets past while it holds the tab that shows (view.h disconnectedHolds): the tab
    // strip's presses and the gestures begun there, and the keys bound to choosing a tab, Command-T, Command-W and
    // Command-Escape, and Escape. Everything else is taken and goes nowhere.
    bool disconnectedPasses(const PrAppEvent& e);
    bool isDismissKey(const PrAppEvent& e) const;   // the policy's ui_keys.dismiss (Escape), no other modifier
    bool composingInField() const;                  // an input method composes in the focused text field
    bool dismissLift_ = false;              // the Escape that backed out of a modal is down: its lift is taken too
    std::optional<PrVec2> outsideTap_;      // a finger went down outside an open picker's card, here: its lift closes it
    bool stripPress_ = false;               // the press under way began in the tab strip, while the card held the tab
    PrUi* ui = nullptr;                     // the window's tree's context, while the window is open; null cuts nothing
    // One round of the window under `root`.
    void build(PrKit* kit, PrLayoutNode root);
    // One round of the window under `root`, inside a box of its own, `box` px, in every frame (iOS, main_ios.cpp): the
    // viewport less its safe area, and only the room above the on-screen keyboard while one covers its foot
    // (keyboard_room.h contentBox). view->extent is that box. The box is there with the keyboard and without it, so the
    // window's nodes stay the same nodes as it comes and goes: built straight into the root while no keyboard showed,
    // they were new each time it rose or fell, the prompt took the focus anew, and the keyboard went down and up
    // every frame (tests/window/test_keyboard_frames.cpp).
    void buildAbove(PrKit* kit, PrLayoutNode root, PrVec2 box);

    // Saves the terminal tabs and the selected tab if they changed (and the window keeps them).
    void keepTerminals();
    void keepSelection();

    // The link's latest state into the window, as each frame's start takes it: the AI tabs, the transcripts, the
    // secret requests and the status line. Never waits. main.cpp calls it before the first frame too, while a --tab
    // waits for the server's AIs.
    void pollLink();
    // Process link state and sign-in without drawing a frame, including while the overlay is hidden.
    void pollBackground();
    // The images replies name (reply_images.h): the asks that ended taken in, the next asks made, what is not drawn let go.
    void stepImages();
    // Command-L's pages of archived sessions (View::archived): those that came taken in, the next asked when the list
    // reached its last row.
    void stepArchived();
    // The "Disconnected" card's notice, at the frame's `time` (seconds): View::disconnected from it.
    void stepDisconnect(double time);

    // Attention (sync/attention.h, docs/ui-configuration.md "Attention"). `attending`: the person can see this window
    // now (shown, with the keyboard; unset: always), so its selected AI tab's session is the one it views, which it
    // reports to the server (ActionKind::View) and the server clears. A "needs you" mark the person is not looking at
    // posts a notification through `notify` (on macOS and Windows the system's, main.cpp); a mark read anywhere
    // withdraws it.
    struct Notice {
        sync::SessionId session = 0;
        std::string ai, title, body;
        bool sound = true;          // ui_flags.notification_sound
        bool whenActive = true;     // ui_flags.notification_when_active
    };
    std::function<bool()> attending;
    std::function<void(const Notice&)> notify;
    std::function<void(sync::SessionId)> withdrawNotice;
    // Each frame, after the link's state: the view report, and the notifications. `nowMs`: the window's clock.
    void stepAttention(std::uint64_t nowMs);
    // The person clicked a notification of `session`: its AI's tab is selected (the caller shows the window). False
    // when no tab shows it.
    bool showSession(sync::SessionId session);
    // Tab i shows session `id`, complete in this frame (the state applied now; its older entries asked for). False when
    // the tab cannot show it (Mirror::show).
    bool switchSession(std::size_t i, sync::SessionId id);

    // The address the server gave for the dashboard tab named `name` (takeDashboards), or empty if it gave none the
    // window can show.
    std::string dashboardUrl(const std::string& name) const;
    std::string dashboardId(const std::string& name) const;
    std::string soundScope() const;
    // The account `session`'s tab is signing in to now (startLogin until settleLogin ends it), else empty: the row the
    // sign-in card highlights (AccountPicker::open signingIn).
    std::string signingIn(sync::SessionId session) const {
        const auto login = pendingLogins_.find(session);
        return login == pendingLogins_.end() ? std::string() : login->second.account;
    }
    // The window's own account state for `session`, for the trace walk (tests/window/window_login_walk.cpp,
    // models/WindowLogin.tla): its pending sign-in (account, the account it switches from, "-" for none, its claim's
    // action and the flow it reopened), each account's claim (its flow and action), the accounts the tab claimed, and
    // the action number of the switch it waits for.
    struct LoginTrace {
        std::string account, from = "-";
        std::uint64_t action = 0, flow = 0, selection = 0;
        std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> claims;
        std::vector<std::string> owned;
    };
    LoginTrace loginTrace(sync::SessionId session) const;

private:
    // event's routing, before a key for a focused text field is read for mac mode.
    bool route(const PrAppEvent& e);
    // Actions the link lost before the server acknowledged them (LinkState::cut): a message among them goes back to its
    // tab as a pending message, and the problem line says what happened. Never silent.
    void showCut(const std::vector<std::uint64_t>& cut);
    // A press, followed until it is a tap (released within kTapSlop of where it went down) or not (View::tapEndsEditing).
    void watchTap(const PrAppEvent& e);
    bool tapping_ = false;
    PrVec2 tapDown_{};
    PrLayoutNode pressedControl_ = kPrLayoutNodeNone;  // the transcript control (View::controls) a press began on
    std::size_t tapTab_ = ~std::size_t(0);      // the active tab's id when the prompt was dismissed
    PromptAttachments attachments_{kMaxAttachmentsHeld};
    // The loads waiting for a reader, in paste order, and how many run (at most kAttachmentReaders).
    std::deque<std::pair<std::uint64_t, AttachmentLoad>> readsWaiting_;
    std::size_t reading_ = 0;
    void startReads();
    void startRead(std::uint64_t id, AttachmentLoad load);
    struct LoadedAttachment {
        std::uint64_t id;
        std::string bytes, error;
    };
    // The loads' results, handed from their threads to the frame's (pollAttachments). Shared with each job, so that a
    // job that ends after the host is gone writes into nothing that has gone.
    struct AttachmentInbox {
        std::mutex lock;
        std::vector<LoadedAttachment> done;
    };
    std::shared_ptr<AttachmentInbox> inbox_ = std::make_shared<AttachmentInbox>();
    bool menuFinger(const PrAppEvent& e);
    bool menuPress_ = false; // a press began in the phone's list (menuFinger)
    std::future<void> uploadWorker_;
    struct UploadResult {
        sync::Action action;
        size_t tab;
        std::string original, error;
        std::vector<Attachment> attachments;    // what the send took, listed again if the upload fails
        std::string typed;                      // the text typed with them, given back if it fails
        std::vector<std::pair<std::string, std::shared_ptr<const std::string>>> placed;  // incoming/ path, bytes
        bool blipped = false;                   // its press blipped (blipped_): taken back if it fails
    };
    std::future<UploadResult> upload_;
    void completeUpload(UploadResult result);
    struct ActiveUpload {
        std::string ai, original;
        sync::SessionId session;
        size_t tab;
        bool blipped;
        std::shared_ptr<std::atomic_bool> cancelled;
    };
    std::optional<ActiveUpload> activeUpload_;
    struct ParkedUpload {
        std::future<UploadResult> result;
        std::future<void> worker; // destroying a running std::async future waits
        std::function<bool(const UploadResult&)> discard;
    };
    std::vector<ParkedUpload> parked_;
    std::function<bool(const UploadResult&)> discardUpload_;
    struct Discard {
        std::future<bool> result;
        std::future<void> worker;
        std::vector<Attachment> attachments;
    };
    std::vector<Discard> discards_;
    // Freeze the target and the goal's ready files on Enter. Later edits and tab changes
    // must not change what is sent after this upload (UploadOrder.tla).
    struct Submission {
        sync::Action action;
        size_t tab;
        std::string ai, instance;
        std::vector<Attachment> files;
        bool command, afterChoice, blipped;
    };
    std::deque<Submission> afterUpload_;
    void deliver(Submission submission);
    sync::Sessions accountState_;
    std::optional<std::string> serverCapabilities_;   // what the server says it does (LinkState); none: not known
    sync::AttentionReporter viewReporter_;
    sync::AttentionNotifier notifier_;
    bool attentionChanged_ = true;          // a new state since the notifications were last worked out
    sync::SessionId attended_ = 0;
    // A switch (or a sign-out) sent and waiting for the exact server result: its action, and for a switch to a named
    // account that account, which the window shows as the session's from the press until the server answers (Glenn,
    // 2026-12-02: every visual change driven by input happens on the input event). A refusal leaves the server's
    // account, which shows again the moment the action is answered.
    struct AccountSelection {
        std::uint64_t action = 0;
        std::string target;     // empty: nothing to show ahead of the server (a relative command, a sign-out)
    };
    std::map<sync::SessionId, AccountSelection> accountSelections_;
    // Follow the person's most recent pick through the first provider reply. A receipt can still exist for
    // a grant the provider has revoked. Each pick can start at most one sign-in.
    struct PickedLogin {
        sync::SessionId session;
        std::string previous, target;
        std::uint64_t action, nextEntry;
        bool switched = false;
    };
    std::optional<PickedLogin> pickedLogin_;
    void settlePickedLogin();
    // The account the window shows for `session`: the one a switch in flight goes to, else the server's.
    const std::string& shownAccount(const sync::SessionView& session) const;
    // /model and /effort sent and not yet answered: what the window shows for the session's model and effort from the
    // press (sessionCapabilities) until the server's state takes the action, applied or refused (pollLink).
    struct SettingSelection {
        std::uint64_t action = 0;
        std::string model, effort;  // empty: the server's
    };
    std::map<sync::SessionId, SettingSelection> settingSelections_;
    void noteSetting(sync::SessionId session, const std::string& text, std::uint64_t action);
    // Sessions an empty Enter's take-queue was sent for: the next person's prompt that shows in each is the take's,
    // which sounded the nudge, and makes no send blip (pollLink). A prompt the person sends drops the mark.
    std::set<sync::SessionId> takes_;
    // Queued prompts whose send blip already played on the press (submit): their prompt shows later, silently.
    std::map<sync::SessionId, int> blipped_;
    void unblip(sync::SessionId session);
    // Input shows at once, on the press, never after the server's round trip (Glenn, 2026-12-02: "everything driven by
    // the user from input, must have immediate change (visuals, sounds...)"), never grey ahead of the server (Glenn,
    // 2026-11-30: grey means stopped; GreyCursor.tla). The model of both is models/PressedLook.tla. Until the server's
    // state answers:
    // A `/goal <text>` pressed (submit), by session: the goal it shows from the press (View::goal), its action's
    // number and the session's transcript length at the press. It gives way to the server's goal once the server holds
    // this one, and goes (the server's goal, or none, shows) once the server applied it and refused it (an answer in
    // the transcript after the press) or left the AI not at work without it.
    struct PressedGoal { std::string text; std::uint64_t action, total; };
    std::map<sync::SessionId, PressedGoal> pressedGoals_;
    void settlePressed();       // drops what the server's state has answered (pollLink)
    // The cursor a tab shows: the server's (sync::cursorOf), save that a send pressed and not yet applied shows the AI at
    // work over the server's idle, and a new session's page shows it at work until its create is answered (PressedLook.tla
    // Shown, PendingIsActive). Nothing pressed ever shows idle (GreyFromServerIdle).
    CursorState cursorShown(std::size_t tabId) const;
    // Whether submit would refuse a send of `text` from tab `i` before anything reaches the link (View::sendRefused).
    bool sendRefused(std::size_t i, const std::string& text) const;
    void sendTakeQueue(sync::SessionId session, std::uint64_t generation);
    void sendStop(const std::string& ai, sync::Action action);
    std::uint64_t composedUnder(const std::string& ai) const;
    struct LocalStop { std::uint64_t number, generation; };
    std::map<std::string, LocalStop> localStops_;
    void sendAfterChoice(const sync::Sessions& state);
    struct AfterChoice { std::size_t tab; sync::Action action; std::string ai; };
    std::map<sync::SessionId, std::vector<AfterChoice>> afterChoice_;   // sent while a limit choice is on its way
    // Entered on a new session's page before the server made it (Command-N), by Tab::id, behind the opening prompt
    // Command-N puts there first (queueOpening): sent once it is made (sendAfterCreate).
    sync::PageQueue afterCreate_;
    // Of those, by Tab::id and text, the Nexus commands (prompt_command) pressed, which played no send blip: whether a
    // press blipped is the command table's (window.star _nexus_command), never a leading "/" (sendAfterCreate).
    std::multiset<std::pair<std::size_t, std::string>> unblipped_;
    sync::SessionWords sessionWords() const;    // ui_text session_unnamed and session_new_prompt
    void queueOpening(std::size_t tabId);
    void sendAfterCreate();
    void newPagesAfterApply();
    void sendDue(std::size_t i);
    // Whether an Enter in the active tab would go to sign-in rather than send (activateSignIn's answer, without acting).
    bool signInTakesEnter() const;
    struct LimitSelection { uint64_t request, action; };
    std::map<sync::SessionId, LimitSelection> limitSelections_;
    LimitOffer currentLimit() const;
    std::map<sync::SessionId, std::string> signInSelections_;
    struct PendingClaim { std::uint64_t flow, action; };
    sync::SessionId selectedSession() const;
    sync::SignInNotices signInFeedback_;     // each session's sign-in notice, each with an end (sync/sign_in_notices.h)
    bool signInRunning(sync::SessionId session) const;
    std::map<std::string, PendingClaim> pendingClaims_; // until the offer changes or this link ends
    // /account (or the sign-in card) after preparation: the selected session/account waiting for verified enrollment.
    struct PendingLogin {
        std::string account;
        std::optional<std::string> switchFrom;
        std::uint64_t action = 0;
        std::uint64_t flow = 0;     // the flow it reopened, this window's already (action 0): it ends with that flow
    };
    std::map<sync::SessionId, PendingLogin> pendingLogins_;
    const sync::ServerAI* rosterOf(sync::SessionId session) const;
    std::optional<std::string> signInTarget() const;
    std::uint64_t claimAccount(sync::SessionId session, const std::string& account, const std::string& ai,
                               bool offMachine);
    void startLogin(const std::string& account, bool select = false);
    void startSessionLogin(sync::SessionId session, const std::string& account, bool select);
    void settleLogin();
    void settleLogin(sync::SessionId id);
    // The email a sign-in of this account asks Claude's page for before it authorizes, or empty for the address as it
    // is (LinkSignIn::chooseAccount; frame_host.cpp).
    std::string chooseAccountFirst(const std::string& account);
    std::set<std::string> askedForAccount_;     // the accounts whose running sign-in asked Claude's page for the account
    std::set<std::string> plainNext_;           // the accounts whose next sign-in opens the address as it is
    void wireAccountMenu();
    const sync::AccountChoice* activeChoice() const;
    const sync::SignInOffer* offerFor(const std::string& account) const;
    void selectSignInAccount();
    void refreshPicker();
    std::optional<AccountPicker> previewAccounts(int direction) const;
    void pickerCommand(const std::string& command);
    void chooseAccount(std::string account);
    void setAccount(sync::SessionId session, const std::string& target, const std::string& previous = {});
    bool activateSignIn();
    const sync::ServerAI* activeAccountRoster() const;
    // The primary conversation's roster: its session's own account, as the server sent it. Null without one.
    const sync::ServerAI* primaryRoster(const sync::SessionView* session) const;
    mutable sync::ServerAI primaryRoster_;   // what primaryRoster last returned
    void wire();
    // The AI tabs from `state` (AIStrip::take): when its AIs changed, the mirror's record of each removed
    // tab forgotten, a session ensured for each added one when there is a link, each name the server sent that is not
    // an AI's logged, the kept drafts saved when they changed, and the notice for a strip without AIs.
    void takeAIs(const sync::Sessions& state);
    // The server's dashboards (sync/dashboards.h): a tab for each in the model (Model::sync_dashboards), and each one's
    // address and profile ID by name. A dashboard the window cannot show, a name or ID given
    // twice, or one past kDashboardsMax gets no tab, and says so on stderr.
    void takeDashboards(const sync::Sessions& state);
    std::map<std::string, sync::Dashboard> dashboards_;   // by tab name, with its address and stable profile id
    std::optional<std::vector<sync::Dashboard>> dashboardsTaken_;   // the list the server last sent; none before
};

} // namespace nexus
