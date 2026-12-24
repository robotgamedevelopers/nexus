// A dashboard tab's page (v1.0.80: src/board.h, carried): the page the server names in Prax's HTML stack, as Prax's browser and its
// incremental example host a page. One DOM agent, one QuickJS engine and one page, run on a thread of the board's own,
// the agent's thread, as Prax's browser runs each tab's page on its own thread: the window never waits on the page
// (AGENTS.md, the frame budget). That thread makes the page (its network, TLS, script engine and fonts) when the tab
// first shows, runs the page's tasks as they come due, moves its scroll, and records the page into a frozen draw list
// whenever it changed: the view commits the page's scenes to a compositor of the board's own, and paint() records that
// compositor's frame (prHtmlViewFlush, prLayoutCompositorPlay). The window's tree shows the latest list in a replaced
// node whose painter embeds it, as the incremental example's pane does. The list fills the page's canvas with its own
// background,
// so the page is opaque edge to edge over the window's see-through fill. After each paint the Cost breakdown panel's
// place is measured, so that nexus's style (page_rules.h page_style) stretches the panel to one gap above the bottom of
// the first screen.
//
// The window's thread hands the page's thread what it needs as messages: each frame's time, display and visibility,
// the pane's extent, the text scale, the events routed to the page, and home. The page's thread hands back what the
// window shows, under a lock: the latest list, the load's state, when it next has work, and the links to open
// (wants_frame says when there is something new).
//
// The address is the active dashboard tab's, as the server the window is linked to gives it (offer: its state's
// dashboards, sync/dashboards.h); the window looks none up itself. One page serves every dashboard tab: a new address
// navigates it. Until there is a page to show, show() gives one line that says what is happening or what failed and
// what to do.
//
// The tab always shows the board. A click on a link that would leave it (page_rules.h link_leaves_page) is canceled, and the
// link is given to the window to open in the system's browser (take_opens); a link to a place on the board scrolls there in the tab. Prax gives a
// host no say over a same-tab navigation (html_window.cpp htmlWindowFollowHyperlink, 903-921, goes to
// prHtmlWindowSetLocation with no host hook), so the board listens for click on each window the page opens, and cancels
// it after the page's own listeners, before the link's activation follows it. A page's script that opens a window asks
// the host (PrHtmlHost::openWindow), which goes to the browser too. Whatever else moves the page off the board, choosing
// the sprint tab brings it back (home).
//
// Background updates keep the page's own polling and rendering alive on its worker, even with the overlay hidden.
// Choosing the tab prepares the latest locally available frame; it never reloads or waits for network replies.
// Forks can disable background updates to suspend tasks while hidden.
//
// Command-R on a dashboard tab reloads the page (reload): the board navigates to its address again, so the page's
// document and every script and sheet it loads are fetched from its server afresh, as a browser's reload does. The
// board's fetcher keeps no HTTP cache (PrFetchNetworkDesc::cache is unset), and a new document starts with an empty
// module map, so nothing of the old build is reused: a new build of the page (index.html, app.js) shows. Its local
// storage (fold preferences, the scroll) is kept, as a browser keeps it. The window goes on showing the page as it was
// until the new one has loaded and settled (or failed, or kReloadHoldSeconds of the window's frames have passed), and
// then shows the new one in a single frame: no blank or half-built page in between, and nothing else of the window
// changes.

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "quickjs.h"

#include "pr/app.h"
#include "pr/draw_list.h"
#include "pr/fetch_intercept.h"
#include "pr/font_set.h"
#include "pr/html_page.h"
#include "pr/html_quickjs.h"
#include "pr/html_view.h"
#include "pr/kit.h"
#include "pr/layout_compositor.h"
#include "pr/text.h"
#include "pr/task.h"

#include "page_rules.h"

#include "app/window/scroll_glide.h"

namespace nexus::app::window_prax {

// A test's outside world for a page: what answers its requests, over Prax's null network (no socket is opened), and its
// clocks (PageView::Desc). Null in production: the platform's sockets and TLS, and the system's clocks.
struct PageHost {
    PrFetchInterceptRequestFn answer = nullptr;
    void* answer_context = nullptr;
    double (*now)(void* context) = nullptr;
    double (*wall_now)(void* context) = nullptr;
    void* clock_context = nullptr;
};

class PageView {
public:
    struct Desc {
        PrFontSet* fonts = nullptr;             // the window's fonts; the page's set is a child with aliases
        PrVec2 initialExtent{};
        // The page's address. Empty: the first one offered (offer), waited for.
        std::string url;
        PageLook look;
        std::string storageDirectory;
        // A test's network: every request goes to `answer`, over Prax's null network, whose loop each frame runs. No
        // socket is opened. Unset: the platform's sockets and TLS.
        PrFetchInterceptRequestFn answer = nullptr;
        void* answerContext = nullptr;
        // The page's clocks (PrHtmlHost now and wallNow), in milliseconds; null for the system's.
        double (*now)(void* context) = nullptr;
        double (*wallNow)(void* context) = nullptr;
        void* clockContext = nullptr;
        // True while the window is on screen (the overlay is shown); unset, always.
        std::function<bool()> visible;
    };

    explicit PageView(const Desc& desc);
    ~PageView();
    PageView(const PageView&) = delete;
    PageView& operator=(const PageView&) = delete;

    // At each frame's start, before its rounds: the frame's time in seconds and its display. Takes the address once it
    // is found, and, while the board shows and the window is on screen, runs the page's due tasks.
    void frame(double seconds, const PrAppDisplay& display);

    // An event while the sprint tab shows (sprint.h route_page_event). Returns true if the page took it and the window
    // should not see it. Keys and the wheel move the page's scroll over the next frames, with momentum, a held arrow
    // scrolls while it is held, and the page bounces at its ends (scroll_glide.h); a trackpad's pixels scroll it at
    // once. With touch pans (setTouchPans), a finger's pan scrolls it as Safari's does on an iPad (scroll_glide.h pan).
    bool event(const PrAppEvent& event);

    bool show(PrKit* kit, PrLayoutNode parent, PrVec2 extent, std::string* problem);
    // Whether the window has something of the page's to show or to carry out at `seconds`: a newer paint, a load that
    // failed or mended, a link to open, or its next timer.
    bool wants_frame(double seconds);
    // The links to open since the last call: web addresses the person clicked, or a script asked for on their click.
    std::vector<std::string> take_opens();
    bool loadFailed() const { return loadFailedShown_; }
    void hidden();
    void setTextScale(float k);
    void setScrollStyle(const window::ScrollTuning& style);
    void setTouchPans(bool pans) { touchPans_.store(pans); }
    void setBackgroundUpdates(bool enabled);
    void setRetrySeconds(double seconds) { retrySeconds_.store(seconds < 1 ? 1 : seconds); }
    // Loads the board again if the page shows another document, or is on its way to one.
    void home();
    void reload();
    void prepare(PrVec2 extent);
    void cancelPreparation();
    bool prepared();
    void hold(bool held) { held_ = held; }
    // For tests: the paint the pane embeds now (null for none).
    const PrDrawList* shownPaint() const { return showing_; }

    // For tests and the screenshot: true once the document has loaded and its first answers have painted, with nothing
    // due now (as of the last step of the page's thread); the line show() gives while there is no page.
    std::uint64_t postedStep();
    bool readyToReveal(std::uint64_t step);
    bool settled();
    std::string problem() const { return said_; }
    // The page's canvas colour at the last paint, which the recorded list fills edge to edge.
    PrColor canvas();
    // How far past an end the page is drawn now, CSS px (scroll_glide.h GlideScroller::overscroll).
    double overscroll();
    // The page's rectangle in the window, px, at the last layout.
    PrRect pane() const { return pane_; }
    // How many paints the page's thread has handed the window to show: one more each time what the window shows
    // changes. A reload holding the page as it was hands over none.
    std::uint64_t handedOver();

    // The active dashboard's address, as the server's latest state gives it (frame_host.h takeDashboards): the page's
    // address when it has none yet. A different ID, address or profile loads a new document. Empty URL: ignored.
    void offer(const std::string& url, const std::string& id = {}, const PageLook& look = {});

    // For tests: waits until the page's thread has taken up everything handed to it so far and said what came of it.
    void wait();
    // For tests: runs `fn` on the page's thread with the page (null before it is made), and waits for it.
    void onPage(const std::function<void(PrHtmlPage* page)>& fn);
    // For tests, on the page's thread: the text of the page's body, and the URL of the document the page shows (empty
    // before it has one).
    std::string bodyText();
    std::string documentUrl();

private:
    // What the window's thread hands the page's thread.
    struct Message {
        enum class Kind { Event, WindowKey, Hidden, Home, Reload, Prepare, Run } kind;
        PrAppEvent event{};                     // Event: placed in the page's CSS px; its text is in `text`
        std::string text;
        std::function<void(PrHtmlPage*)> run;  // Run
        double time = 0;                        // the window's frame when it was handed over, s
    };
    // What the page's thread hands back, as of its last step.
    struct Shown {
        bool opened = false;                    // the page is made
        bool failed = false;                    // its load failed (`error` says why) and it tries again at `retryAt`
        std::string error;
        double retryAt = 0;
        PrDrawList* recorded = nullptr;         // the page as last painted, frozen, one reference held here
        PrColor canvas{};
        double overscroll = 0;
        bool settled = false;
        bool busy = false;                      // work is due now: tasks, a paint, the scroll moving
        double nextTask = -1;                   // ms until the page's next timer, or -1 for none
        std::vector<std::string> opens;         // links to open in the system's browser
    };

    bool showPage(PrKit* kit, PrLayoutNode parent, PrVec2 extent, std::string* problem);
    // Returns the message's count in posted_: the step whose taken_ reaches it takes the message up.
    std::uint64_t post(Message message);

    // The page's thread.
    void run();
    void step(std::vector<Message>& inbox);
    void publish();
    void openPage();
    void closePage();
    void navigate();
    void runTasks();
    void paint();
    void addPageStyle();
    PanelFit measure_fit();
    void fit_panel();
    PrDomElement* scroller();
    PrDomElement* find(const std::string& selector);   // in the page's document; null for none, or an empty selector
    bool scrollEvent(const PrAppEvent& event);
    void endScroll();
    std::string pageUrl() const;

    // A script of the page's that never ends, or a module that waits for ever, holds the page's thread and never the
    // window's; it is ended when the window needs the thread: to close, or for a new address or a reload.
    static int scriptEnds(JSRuntime* runtime, void* context);
    static bool waitForModule(void* context, double delay);
    static double clockNow(void* context);
    static double clockWallNow(void* context);

    static void loaded(void* context, PrHtmlPage* page, PrStatus status);
    static void windowOpened(void* context, PrHtmlPage* page);
    static void openWindow(void* context, PrHtmlPage* page, PrStringView url);
    static void linkClicked(void* context, PrDomEvent* event);
    static void documentCommitted(void* context, PrHtmlPage* page);

    Desc desc_;

    // The window's thread's.
    bool loadFailedShown_ = false;          // the last show() gave no page for a failed load
    std::string said_;                      // the line show() gave last, or empty if it showed the page
    PrDrawList* showing_ = nullptr;         // the list the pane embeds, one reference held here
    bool held_ = false;                     // Board::hold: the pane keeps showing_ and asks for no frame
    double windowTime_ = 0;
    PrAppDisplay windowDisplay_ = prAppDisplayDefault();
    PrRect pane_{};                         // the page's rectangle in the window, px, at the last layout
    bool pressInPage_ = false;
    bool shown_ = false;                    // the sprint tab showed at the last round
    float windowZoom_ = 1;

    // Between the threads, under `mutex_`: the inbox, the frame's state for the page's thread, and what it shows.
    std::mutex mutex_;
    std::condition_variable wake_;          // the page's thread, while it has no page or the page is off screen
    std::condition_variable stepped_;       // a step ended (wait)
    bool ending_ = false;
    std::atomic<bool> stopScripts_{false};  // whether a script now running is to end
    std::vector<Message> inbox_;
    std::uint64_t posted_ = 0;              // what was handed over, counted, and what the page's thread took up
    std::uint64_t taken_ = 0;
    std::uint64_t done_ = 0;
    // The step that takes up the last navigation the window asked for (offer, reload): settled() is false until the
    // page's thread has finished it, so that a settle published for the page before it is never read as the new one's.
    std::uint64_t navigatedStep_ = 0;
    double time_ = 0;                       // the window's last frame
    PrAppDisplay display_ = prAppDisplayDefault();
    std::uint64_t refreshStep_ = 0;
    bool backgroundUpdates_ = true;
    // How long after a failed load, or a failed lookup of the address, the board tries again, while it shows
    // (ui_style dashboard_retry_seconds).
    std::atomic<double> retrySeconds_{10};
    std::atomic<bool> touchPans_{false};
    bool prewarming_ = false;
    bool onScreen_ = false;
    std::string lookupError_;               // protected by mutex_
    std::string offeredUrl_;                // the last address offered, protected by mutex_
    std::string offeredId_;
    PageLook offeredLook_;
    bool urlTaken_ = false;                 // the page's thread holds its address (pageUrl_), protected by mutex_
    PrVec2 extent_{};                       // the pane's, px
    float zoom_ = 1;
    window::ScrollTuning scrollStyle_;
    PrDomAgent* waiting_ = nullptr;         // the agent the page's thread waits on, to wake it
    Shown out_;
    std::uint64_t handedOver_ = 0;          // protected by mutex_

    // The page's thread's own. Prax: fonts, network, agent, engine, page and view.
    PrFontSet* fonts_ = nullptr;
    PrTextShaper* shaper_ = nullptr;
    PrTextFont* font_ = nullptr;
    PrCompressCodecSet* compress_ = nullptr;
    PrImageCodecSet* images_ = nullptr;
    PrNet* net_ = nullptr;
    bool nullNet_ = false;
    PrTls* tls_ = nullptr;
    PrHttp* http_ = nullptr;
    PrFetchNetwork* network_ = nullptr;
    PrFetchNetwork* fetcher_ = nullptr;
    PrTaskPool* storagePool_ = nullptr;
    bool restoreScroll_ = true;
    long savedScroll_ = -1;
    PrHtmlStorageProvider* localStorage_ = nullptr;
    PrHtmlStorageProvider* sessionStorage_ = nullptr;
    PrDomAgent* agent_ = nullptr;
    PrJsHtmlEngine* engine_ = nullptr;
    PrHtmlPage* page_ = nullptr;
    // The view commits the page's scenes here, on the page's thread, and paint() records the compositor's frame of them
    // into the frozen list: a compositor of the board's own, with no thread and no presenting, on the page's clock.
    PrLayoutCompositor* compositor_ = nullptr;
    PrHtmlView* view_ = nullptr;
    std::string prelude_;
    PageLook requestedLook_;  // accompanies pageUrl_ over the thread boundary
    PageLook document_look_;   // only the matching main document's realm takes it
    std::string pageUrl_;               // the address, as handed over
    double frameTime_ = 0;              // the window's last frame, s
    PrAppDisplay pageDisplay_ = prAppDisplayDefault();
    bool visible_ = false;              // on screen: the tab shows and the window is visible
    PrVec2 pageExtent_{};               // the pane's, px
    float pageZoom_ = 1;
    enum class Load { None, Loading, Loaded, Failed };
    Load load_ = Load::None;
    bool ownLoad_ = false;              // the load in flight is the board's own (navigate)
    std::string home_;                  // the board's document's URL, without its fragment, as its own load ended
    std::string loadError_;
    double retryAt_ = 0;
    PrDrawList* recorded_ = nullptr;    // the page as last painted, frozen
    PrColor canvas_{};                  // the page's canvas colour at the last paint
    bool dirty_ = true;
    PrVec2 viewport_{};                 // the extent the page was last painted at, in CSS px
    PanelFit fit_;                    // the Cost breakdown as last styled; its top -1 for none
    float paintedZoom_ = 0;
    bool hiddenSet_ = false;            // the page's visibility is hidden
    std::vector<std::string> opens_;    // links to open, until published
    // A reload (reload) in flight: what the window shows stays the page as it was until the new one is ready, or until
    // the window's frame passes revealBy_, s.
    bool reloading_ = false;
    double revealBy_ = 0;
    // The page's scroll as keys and the wheel move it (scroll_glide.h).
    window::GlideScroller scroller_;

    std::thread thread_;                // last: it starts once everything above is made
};

} // namespace nexus::app::window_prax
