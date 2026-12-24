#include "pr/compress_select.h"
#include "pr/image_select.h"
#include "page_view.h"

#include <algorithm>
#include <cmath>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <chrono>
#include <thread>
#include <utility>

#include "pr/compress.h"
#include "pr/css.h"
#include "pr/css_presentation.h"
#include "pr/css_view.h"
#include "pr/dom.h"
#include "pr/fetch.h"
#include "pr/html.h"
#include "pr/html_storage.h"
#include "pr/http.h"
#include "pr/image.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/net.h"
#include "pr/net_null.h"
#include "pr/svg_quickjs.h"
#include "pr/time.h"
#include "pr/tls.h"
#include "pr/ui.h"
#include "pr/url.h"
#include "pr/url_quickjs.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/fetch_select.h"
#include "pr/http_select.h"
#include "pr/net_select.h"
#include "pr/task_select.h"
#include "pr/text_select.h"
#include "pr/tls_select.h"
#endif

namespace nexus::app::window_prax {

using namespace nexus::app::window;   // the scroller's names (app/window/scroll_glide.h)


namespace {

// How long a step of the page's thread runs the page's due tasks, in milliseconds, before it paints: a long load
// renders as it goes. As Prax's browser runs its pages, on a thread of their own.
constexpr double kTaskBudget = 8;

// The longest a reload keeps the page as it was on screen while the new one loads, in seconds of the window's frames:
// past it, the new page shows as far as it has come.
constexpr double kReloadHoldSeconds = 5;

// The names the board's style sheets ask for that are not the names of families: the system's own faces under their
// marketing and engine names. Each goes to the family the font set's system gives the generic.
struct Alias {
    const char* name;
    PrFontGeneric generic;
};
constexpr Alias kAliases[] = {
    {"-apple-system", PrFontGeneric_SystemUi},
    {"BlinkMacSystemFont", PrFontGeneric_SystemUi},
    {"SF Pro Text", PrFontGeneric_SystemUi},
    {"SF Pro Display", PrFontGeneric_SystemUi},
    {"SF Pro Rounded", PrFontGeneric_UiRounded},
    {"SF Mono", PrFontGeneric_UiMonospace},
    {"SFMono-Regular", PrFontGeneric_UiMonospace},
};

PrStringView sv(std::string_view s) {
    return PrStringView{s.data(), s.size()};
}

std::string taken(PrRawString s) {
    PrStringView v = prRawStringView(&s);
    std::string copy = v.data != nullptr ? std::string(v.data, v.size) : std::string();
    prRawStringReset(&s);
    return copy;
}

// The page as last recorded, embedded in the window's list, clipped to the pane (the incremental example's paintPage).
void paintPage(void* context, PrVec2 extent, PrDrawList* list) {
    prDrawListPushClipRect(list, PrRect{0, 0, extent.x, extent.y}, PrDrawEdges_Aliased);
    prDrawListEmbed(list, static_cast<PrDrawList*>(context), PrDVec2{0, 0});
    prDrawListPopClip(list);
}

void retainPage(void* context) {
    prDrawListRetain(static_cast<PrDrawList*>(context));
}

void releasePage(void* context) {
    prDrawListRelease(static_cast<PrDrawList*>(context));
}

// The fetcher, HTTP and the null network's own fetcher are freed on the network's loop, after the cancels of the
// page's fetches (Prax's browser, closeShared).
struct NetParts {
    PrFetchNetwork* fetcher;
    PrFetchNetwork* network;
    PrHttp* http;
};

void destroyOnLoop(void* context) {
    NetParts& parts = *static_cast<NetParts*>(context);
    prFetchNetworkDestroy(parts.fetcher);
    prFetchNetworkDestroy(parts.network);
    prHttpDestroy(parts.http);
}

// The compositor's frame into `list`: its canvas colour.
PrColor16 play(PrLayoutCompositor* compositor, PrDrawList* list) {
#if defined(NEXUS_PRAX_UPSTREAM)
    return prLayoutCompositorPlay(compositor, 0, prAffine2Identity(), list);
#else
    return prLayoutCompositorPlay(compositor, 0, list);
#endif
}

std::string_view withoutFragment(std::string_view url) {
    return url.substr(0, url.find('#'));
}

// The identity of the board's click listener on each window (PrDomEventListener::identity): the same each time, as the
// listener is.
constexpr uint64_t kLinkListener = 0x6e657875736c6e6bull;

// How many targets of a click's path the board looks through for its link.
constexpr uint32_t kPathCapacity = 64;

std::string statusName(PrStatus status) {
    switch (status) {
        case PrStatus_Io: return "the server could not be reached or did not answer";
        case PrStatus_NotFound: return "the server has no such page";
        default: return "status " + std::to_string(int(status));
    }
}

// The page's own scroll (its document's scrolling element), as the scroller sees it. Only the page's own scroll moves
// smoothly: a box of the page that scrolls by itself moves at once, as Prax moves it.
class PageScroll final : public GlidePage {
public:
    PageScroll(PrDomElement* element, PrCssPresentation* presentation)
        : element_(element), presentation_(presentation) {}
    double top() override { return prCssElementScrollTop(element_); }
    // The document's scrolling element scrolls the viewport, which a presentation names kPrLayoutNodeNone.
    double heading() override {
        if (presentation_ == nullptr) return top();
        PrLayoutVec target{};
        prCssPresentationScrollTarget(presentation_, kPrLayoutNodeNone, &target);
        return prLayoutUnitToPxDouble(target.y);
    }
    void setTop(double y) override { prCssElementSetScrollTop(element_, y); }
    double max() override {
        return std::max(0, prCssElementScrollHeight(element_) - prCssElementClientHeight(element_));
    }
    double height() override { return prCssElementClientHeight(element_); }

private:
    PrDomElement* element_;
    PrCssPresentation* presentation_;
};

} // namespace


// ---------------------------------------------------------------------------------------------------------------------
// The window's thread

PageView::PageView(const Desc& desc) : desc_(desc) {
    extent_ = desc.initialExtent;
    prewarming_ = extent_.x > 0 && extent_.y > 0;
    turns_.posted = extent_.x > 0 && extent_.y > 0 ? 1 : 0;
    const ZoneNames zones = local_zone_names();
    prelude_ = page_prelude(zones.standard, zones.daylight);
    thread_ = std::thread([this] { run(); });
}

PageView::~PageView() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        turns_.end();
        if (waiting_ != nullptr) {
            prDomAgentStop(waiting_);
        }
    }
    wake_.notify_all();
    thread_.join();     // the page's thread frees the page as it ends (closePage)
    prDrawListRelease(showing_);
    prDrawListRelease(out_.recorded);
}

std::uint64_t PageView::post(Message message, bool navigates) {
    message.time = windowTime_;
    std::uint64_t step;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        inbox_.push_back(std::move(message));
        step = turns_.post(navigates);
        if (waiting_ != nullptr) {
            prDomAgentWake(waiting_);
        }
    }
    wake_.notify_one();
    return step;
}

void PageView::frame(double seconds, const PrAppDisplay& display) {
    windowTime_ = seconds;
    windowDisplay_ = display;
    const bool onScreen = shown_ && (!desc_.visible || desc_.visible());
    // The frame, for the page's thread: while the page is on screen, and once as it leaves.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool tick = onScreen || onScreen_ || turns_.done < turns_.refresh || (backgroundUpdates_ && desc_.now);
        time_ = seconds;
        display_ = display;
        onScreen_ = onScreen;
        if (tick) {
            turns_.post();
            if (waiting_ != nullptr) {
                prDomAgentWake(waiting_);
            }
        }
    }
    wake_.notify_one();
}

std::vector<std::string> PageView::take_opens() {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(out_.opens, {});
}

bool PageView::wants_frame(double seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!out_.opens.empty()) return true;
    if (!shown_ || held_) return false;
    if (out_.failed != loadFailedShown_) return true;
    if (out_.failed) return seconds >= out_.retryAt;
    return out_.busy || out_.recorded != showing_ ||
        (out_.nextTask >= 0 && windowTime_ + out_.nextTask / 1000 <= seconds);
}

void PageView::offer(const std::string& url, const std::string& id, const PageLook& look) {
    bool taken;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (url.empty() || (offeredUrl_ == url && offeredId_ == id && offeredLook_ == look)) return;
        offeredLook_ = look;
        offeredId_ = id;
        offeredUrl_ = url;
        taken = urlTaken_;
    }
    if (!taken) {
        wake_.notify_one();
        return;
    }
    // The page's thread owns its address now: another dashboard's is a navigation there, in order with the rest.
    post(Message{Message::Kind::Run, {}, {}, [this, url, look](PrHtmlPage*) {
        requestedLook_ = look;
        pageUrl_ = url;
        home_.clear();
        if (page_ != nullptr) {
            endScroll();
            navigate();
        }
    }}, true);
}

bool PageView::show(PrKit* kit, PrLayoutNode parent, PrVec2 extent, std::string* problem) {
    said_.clear();
    bool page = showPage(kit, parent, extent, &said_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        loadFailedShown_ = !page && out_.failed;
    }
    if (!page) {
        *problem = said_;
    }
    return page;
}

bool PageView::showPage(PrKit* kit, PrLayoutNode parent, PrVec2 extent, std::string* problem) {
    shown_ = true;
    PrUi* ui = kit->ui;
    PrLayoutTree* tree = kit->tree;
    const bool onScreen = !desc_.visible || desc_.visible();
    bool opened = false;
    bool failed = false;
    double retryAt = 0;
    bool busy = false;
    double nextTask = -1;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (extent.x != extent_.x || extent.y != extent_.y) {
            extent_ = extent;
            turns_.post();
            if (waiting_ != nullptr) {
                prDomAgentWake(waiting_);
            }
        }
        *problem = lookupError_;
        opened = out_.opened;
        failed = out_.failed;
        if (failed) {
            *problem = out_.error;
        }
        retryAt = out_.retryAt;
        busy = out_.busy;
        nextTask = out_.nextTask;
        // Held (Board::hold), the pane keeps the page it showed: nothing changes under the "Disconnected" card.
        if (out_.recorded != showing_ && !(held_ && showing_ != nullptr)) {
            prDrawListRelease(showing_);
            showing_ = out_.recorded;
            if (showing_ != nullptr) {
                prDrawListRetain(showing_);
            }
        }
    }
    wake_.notify_one();
    // Held with a page drawn, that page shows whatever the page's thread has come to since (a load failed, a page
    // not yet made again).
    const bool keep = held_ && showing_ != nullptr;
    if (!opened && !keep) {
        if (onScreen) {
            prUiRequestFrame(ui);
        }
        return false;
    }
    if (failed && !keep) {
        if (onScreen) {
            prUiRequestFrameAt(ui, retryAt);
        }
        return false;
    }
    if (showing_ == nullptr) {
        if (onScreen) {
            prUiRequestFrame(ui);
        }
        return false;
    }
    // The pane: a replaced element of the extent given, whose painter embeds the page (incremental.cpp 729-737).
    PrLayoutNode pane = prLayoutTreeFrameReplaced(tree, parent, 0, 0);
    PrKitPlace place{};
    place.width = prKitPx(extent.x);
    place.height = prKitPx(extent.y);
    place.flex = PrKitFlex_Fixed;
    prKitPlace(kit, pane, place);
    PrLayoutContent content{.kind = PrLayoutContentKind_Painter};
    content.painter = PrLayoutPainter{.context = showing_, .paint = paintPage, .measure = nullptr,
        .retain = retainPage, .release = releasePage};
    prLayoutTreeFrameSetContent(tree, pane, &content);
    PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(tree, pane, PrLayoutCoordinates_Viewport));
    if (bounds.right - bounds.left >= 1 && bounds.bottom - bounds.top >= 1) {
        pane_ = bounds;
    }
    // The next frame: now if the page has work due (its thread wakes the app when a new paint is ready), at its next
    // timer, or none.
    if (onScreen && !held_) {
        if (busy) {
            prUiRequestFrame(ui);
        } else if (nextTask > 0) {
            prUiRequestFrameAt(ui, windowTime_ + nextTask / 1000);
        }
    }
    return true;
}

void PageView::hidden() {
    if (shown_) {
        post(Message{Message::Kind::Hidden, {}, {}, {}});
    }
    shown_ = false;
    pressInPage_ = false;
}

void PageView::setScrollStyle(const window::ScrollTuning& style) {
    std::lock_guard<std::mutex> lock(mutex_);
    static_assert(sizeof(ScrollTuning) == 10 * sizeof(double), "numbers alone, compared as they are");
    if (std::memcmp(&scrollStyle_, &style, sizeof style) == 0) return;
    scrollStyle_ = style;
    turns_.post();
    if (waiting_ != nullptr) prDomAgentWake(waiting_);
    wake_.notify_all();
}

void PageView::setBackgroundUpdates(bool enabled) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (backgroundUpdates_ == enabled) return;
    backgroundUpdates_ = enabled;
    turns_.post();
    if (waiting_) prDomAgentWake(waiting_);
    wake_.notify_one();
}

void PageView::setTextScale(float k) {
    if (k <= 0 || k == windowZoom_) {
        return;
    }
    windowZoom_ = k;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        zoom_ = k;
        turns_.post();
        if (waiting_ != nullptr) {
            prDomAgentWake(waiting_);
        }
    }
    wake_.notify_one();
}

void PageView::prepare(PrVec2 extent) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (extent.x > 0 && extent.y > 0) extent_ = extent;
        turns_.refresh = turns_.posted + 1;
    }
    post(Message{Message::Kind::Prepare, {}, {}, {}});
}

void PageView::cancelPreparation() {
    std::lock_guard<std::mutex> lock(mutex_);
    turns_.refresh = 0;
    if (waiting_) prDomAgentWake(waiting_);
}

bool PageView::prepared() {
    std::lock_guard<std::mutex> lock(mutex_);
    return turns_.done >= turns_.refresh;
}

void PageView::home() {
    post(Message{Message::Kind::Home, {}, {}, {}});
}

void PageView::reload() {
    post(Message{Message::Kind::Reload, {}, {}, {}}, true);
}

void PageView::letGo() {
    if (shown_) post(Message{Message::Kind::WindowKey, {}, {}, {}});
}

bool PageView::event(const PrAppEvent& e) {
    if (!shown_ || showing_ == nullptr) {
        return false;
    }
    PrVec2 at{};
    const bool positioned = prAppEventPosition(&e, &at);
    const bool inPage = positioned && at.x >= pane_.left && at.x < pane_.right && at.y >= pane_.top &&
        at.y < pane_.bottom;
    PageRoute route = route_page_event(e, inPage, pressInPage_);
    if (e.kind == PrAppEventKind_PointerDown) {
        pressInPage_ = route == PageRoute::Page;
    }
    if (route == PageRoute::Window) {
        // A key of the window's (a tab's Command-digit, say) ends a held arrow's scrolling.
        if (e.kind == PrAppEventKind_KeyDown) {
            post(Message{Message::Kind::WindowKey, {}, {}, {}});
        }
        return false;
    }
    // A drag's data and a trackpad's touches are the platform's, valid only while the event is delivered: they stay on
    // this thread, and the page does not see them.
    const bool platformData = e.kind == PrAppEventKind_TrackpadTouches || e.kind == PrAppEventKind_DragEnter ||
        e.kind == PrAppEventKind_DragOver || e.kind == PrAppEventKind_DragLeave || e.kind == PrAppEventKind_Drop ||
        e.kind == PrAppEventKind_DragPromise;
    if (!platformData) {
        // In the page's CSS px: its position from the pane's corner, and a trackpad's pixel deltas, over the text scale.
        Message m{Message::Kind::Event, prAppEventPlaced(&e, PrVec2{pane_.left, pane_.top}, windowZoom_), {}, {}};
        const PrStringView text = prAppEventText(&m.event);
        m.text.assign(text.data != nullptr ? text.data : "", text.size);
        post(std::move(m));
    }
    if (e.kind == PrAppEventKind_PointerUp) {
        pressInPage_ = false;
    }
    return route == PageRoute::Page;
}

std::uint64_t PageView::postedStep() {
    std::lock_guard<std::mutex> lock(mutex_);
    return turns_.posted;
}

bool PageView::readyToReveal(std::uint64_t step) {
    std::lock_guard<std::mutex> lock(mutex_);
    return turns_.done >= step;
}

bool PageView::settled() {
    std::lock_guard<std::mutex> lock(mutex_);
    // Until the step that takes up the last navigation has published, out_ says how the page before it stood: a step
    // already running when the navigation came (the page's own timer, say) publishes the old page as settled, and the
    // page's thread may answer the new page's request before it publishes at all.
    return out_.settled && turns_.current();
}

PrColor PageView::canvas() {
    std::lock_guard<std::mutex> lock(mutex_);
    return out_.canvas;
}

std::uint64_t PageView::handedOver() {
    std::lock_guard<std::mutex> lock(mutex_);
    return handedOver_;
}

double PageView::overscroll() {
    std::lock_guard<std::mutex> lock(mutex_);
    return out_.overscroll;
}

void PageView::wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    const std::uint64_t posted = turns_.posted;
    wake_.notify_one();
    stepped_.wait(lock, [&] { return turns_.done >= posted || turns_.ending; });
}

void PageView::onPage(const std::function<void(PrHtmlPage* page)>& fn) {
    post(Message{Message::Kind::Run, {}, {}, fn});
    wait();
}

std::string PageView::bodyText() {
    std::string text;
    onPage([&](PrHtmlPage* page) {
        if (page == nullptr) {
            return;
        }
        PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page));
        PrDomElement* body = document != nullptr ? prDomDocumentBody(document) : nullptr;
        text = body != nullptr ? taken(prDomNodeTextContent(prDomElementAsNode(body))) : std::string();
    });
    return text;
}

std::string PageView::documentUrl() {
    std::string url;
    onPage([&](PrHtmlPage*) { url = pageUrl(); });
    return url;
}

// ---------------------------------------------------------------------------------------------------------------------
// The page's thread

void PageView::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    pageUrl_ = desc_.url;
    requestedLook_ = desc_.look;
    if (pageUrl_.empty()) {
        lookupError_ = "waiting for nexus-server to say where this dashboard is";
        // Frames are acknowledged while it waits. The wait has a predicate: a frame posted before this thread first
        // waits must not be missed, or its poster waits for ever (wait()).
        while (!turns_.ending && offeredUrl_.empty()) {
            turns_.done = turns_.posted;
            stepped_.notify_all();
            wake_.wait(lock, [&] { return turns_.ending || !offeredUrl_.empty() || turns_.done != turns_.posted; });
        }
        turns_.done = turns_.posted;
        stepped_.notify_all();
        lookupError_.clear();
        pageUrl_ = offeredUrl_;
        requestedLook_ = offeredLook_;
    }
    urlTaken_ = true;
    for (;;) {
        if (turns_.ending) {
            break;
        }
        if (inbox_.empty() && !turns_.waiting()) {
            if (agent_ != nullptr && (backgroundUpdates_ || onScreen_ || turns_.done < turns_.refresh || prewarming_)) {
                // Until a task can run, a message comes, the layout thread finishes, or the window wakes it.
                waiting_ = agent_;
                lock.unlock();
                prDomAgentWait(agent_, -1);
                lock.lock();
                waiting_ = nullptr;
            } else {
                wake_.wait(lock, [this] { return turns_.ending || !inbox_.empty() || turns_.waiting(); });
            }
            if (turns_.ending) {
                break;
            }
        }
        std::vector<Message> inbox;
        inbox.swap(inbox_);
        const std::uint64_t turn = turns_.take();
        frameTime_ = time_;
        pageDisplay_ = display_;
        visible_ = backgroundUpdates_ || onScreen_ || turns_.done < turns_.refresh || prewarming_;

        pageExtent_ = extent_;
        pageZoom_ = zoom_;
        scroller_.tuning = scrollStyle_;
        lock.unlock();
        step(inbox);
        publish();
        lock.lock();
        turns_.finish(turn);
        stepped_.notify_all();
    }
    turns_.done = turns_.posted;
    stepped_.notify_all();
    lock.unlock();
    closePage();
}

void PageView::step(std::vector<Message>& inbox) {
    if (page_ != nullptr && hiddenSet_ == visible_) {
        prHtmlPageSetVisibility(page_, PrHtmlVisibility(visible_ ? PrHtmlVisibility_Visible : PrHtmlVisibility_Hidden));
        hiddenSet_ = !visible_;
    }
    // Each message at the frame it came in, as the window's thread would have taken it then; then this frame.
    const double now = frameTime_;
    for (Message& m : inbox) {
        frameTime_ = std::min(m.time, now);
        switch (m.kind) {
            case Message::Kind::Run:
                m.run(page_);
                break;
            case Message::Kind::Hidden:
                endScroll();
                break;
            case Message::Kind::WindowKey:
                if (scroller_.held()) {
                    scroller_.release(frameTime_);
                }
                break;
            case Message::Kind::Prepare:
                // Render the latest local DOM at the requested extent. Polling is independent of selection.
                endScroll();
                break;
            case Message::Kind::Home:
                if (page_ != nullptr && !pageUrl_.empty() && !home_.empty()) {
                    const bool away = withoutFragment(pageUrl()) != home_ ||
                        (prHtmlPageIsNavigating(page_) && !ownLoad_);
                    if (away) {
                        endScroll();
                        navigate();
                    }
                }
                break;
            case Message::Kind::Reload:
                // Before the page is made there is nothing to reload: its first load fetches everything anyway.
                if (page_ != nullptr && !pageUrl_.empty()) {
                    endScroll();
                    reloading_ = true;
                    revealBy_ = frameTime_ + kReloadHoldSeconds;
                    navigate();
                }
                break;
            case Message::Kind::Event:
                if (view_ != nullptr && recorded_ != nullptr) {
                    prAppEventSetText(&m.event, PrStringView{m.text.data(), m.text.size()});
                    scrollEvent(m.event);
                    dirty_ = true;
                }
                break;
        }
    }
    frameTime_ = now;
    if (!visible_) {
        endScroll();
        return;
    }
    if (pageUrl_.empty()) {
        return;
    }
    if (page_ == nullptr) {
        openPage();
        navigate();
    } else if (load_ == Load::Failed && frameTime_ >= retryAt_) {
        navigate();
    }
    if (PrDomElement* s = scroller(); s != nullptr && scroller_.busy()) {
        PageScroll page(s, prHtmlPagePresentation(page_));
        if (scroller_.frame(page, frameTime_)) {
            dirty_ = true;
        }
    }
    runTasks();
    if (load_ != Load::Failed) {
        paint();
    }
}

void PageView::publish() {
    const double delay = agent_ != nullptr ? prDomAgentNextTaskDelay(agent_) : -1;
    // The profile may name an element the page fills once it has accepted its first answer (nova-sprint's chart).
    auto* waited = find(document_look_.wait_child);
    const bool chartReady = !waited || !find(document_look_.wait_if) ||
        prDomNodeFirstElementChild(prDomElementAsNode(waited));
    const bool settled = chartReady && delay != 0 && page_ != nullptr && load_ == Load::Loaded && recorded_ != nullptr && !dirty_ &&
        !prHtmlPageIsFetching(page_);
    if (settled && !home_.empty() && withoutFragment(pageUrl()) == home_) {
        auto* window = prHtmlPageWindow(page_);
        auto* storage = prHtmlWindowStorage(window, PrHtmlStorageKind_Local);
        auto* scroll = scroller();
        if (storage && scroll) {
            const auto key = sv("nexus-dashboard-scroll");
            if (restoreScroll_) {
                restoreScroll_ = false;
                const auto stored = taken(prHtmlStorageGetItem(storage, key));
                long top = 0;
                auto parsed = std::from_chars(stored.data(), stored.data() + stored.size(), top);
                if (parsed.ec == std::errc{} && top > 0) {
                    prCssElementSetScrollTop(scroll, top);
                    dirty_ = true;
                    paint();
                }
            }
            const long top = std::lround(prCssElementScrollTop(scroll));
            if (top != savedScroll_) {
                prHtmlStorageSetItem(storage, key, sv(std::to_string(top)));
                savedScroll_ = top;
            }
        }
    }
    // A reload keeps the page as it was on screen until the new one has loaded and settled, has failed (which the
    // window says), or has had its time.
    if (reloading_ && ((load_ == Load::Loaded && settled) || load_ == Load::Failed || frameTime_ >= revealBy_)) {
        reloading_ = false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // A poll in flight must not withhold a completed local paint.
        if (!reloading_ && recorded_ && !dirty_ && out_.recorded != recorded_) {
            prDrawListRelease(out_.recorded);
            out_.recorded = recorded_;
            if (recorded_ != nullptr) {
                prDrawListRetain(recorded_);
            }
            ++handedOver_;
        }
        const bool failed = load_ == Load::Failed;
        out_.opened = page_ != nullptr;
        out_.failed = failed;
        out_.error = loadError_;
        out_.retryAt = retryAt_;
        out_.canvas = canvas_;
        out_.overscroll = scroller_.overscroll();
        out_.settled = settled;
        if (settled || failed) prewarming_ = false;
        // While a reload holds the old page, the window keeps its frames coming, so that the hold's time runs.
        out_.busy = !failed && (dirty_ || scroller_.busy() || delay == 0 || reloading_);   // a failed load waits for retryAt
        out_.nextTask = delay;
        for (std::string& url : opens_) {
            out_.opens.push_back(std::move(url));
        }
        opens_.clear();
    }
}

void PageView::openPage() {
    // The page's fonts: the window's, with the system's faces under the names the board asks for.
    fonts_ = prFontSetCreate(desc_.fonts);
    for (const Alias& a : kAliases) {
        PrStringView family = prFontSetGenericFamily(desc_.fonts, a.generic);
        if (family.size != 0) {
            prFontSetAlias(fonts_, sv(a.name), family);
        }
    }
    // The page's text is shaped on the agent's layout thread as well as this one: a shaper of its own (Prax's browser).
    shaper_ = prTextShaperCreate(PrTextShaperBackend_Default);
    PrTextFontDesc font{.set = fonts_, .style = prFontStyleDefault()};
    font_ = prTextFontCreate(&font);
    compress_ = prCompressCodecSetCreateDefault();
    images_ = compress_ != nullptr ? prImageCodecSetCreateDefault(compress_) : nullptr;

    if (desc_.answer != nullptr) {
        net_ = prNetNullCreate();
        nullNet_ = true;
        PrFetchInterceptDesc intercept{.net = net_, .request = request, .context = this};
        fetcher_ = prFetchInterceptCreate(&intercept);
    } else {
        net_ = prNetCreate(PrNetBackend_Default);
        tls_ = net_ != nullptr ? prTlsCreate(PrTlsBackend_Default, net_) : nullptr;
        if (net_ != nullptr) {
            PrHttpDesc http{.net = net_, .tls = tls_};
            http_ = prHttpCreate(PrHttpBackend_Default, &http);
            PrFetchNetworkDesc fetch{.net = net_, .http = http_, .compress = compress_};
            network_ = prFetchNetworkCreate(PrFetchNetworkBackend_Default, &fetch);
            PrFetchInterceptDesc intercept{.net = net_, .request = request, .context = this, .next = network_};
            fetcher_ = network_ != nullptr ? prFetchInterceptCreate(&intercept) : nullptr;
        }
    }
    // The page owns its fold preferences in origin-scoped local storage.
    PrHtmlStorageProviderDesc storage{.quotaBytes = kPrHtmlStorageQuotaBytes};
    sessionStorage_ = prHtmlStorageProviderCreate(&storage);
    if (!desc_.storageDirectory.empty()) {
        storagePool_ = prTaskPoolCreate(PrTaskPoolBackend_Default, 1);
        if (storagePool_) {
            storage.directory = sv(desc_.storageDirectory);
            storage.pool = storagePool_;
        }
    }
    localStorage_ = prHtmlStorageProviderCreate(&storage);

    // A task posted to the agent (a fetch's answer, say) ends the page's thread's wait by itself (prDomAgentWait).
    agent_ = prDomAgentCreate(nullptr);
    // The board draws its charts with SVG made by createElementNS, and reads URLs.
    static PrJsHtmlBind* const kBinds[] = {prJsSvgBind, prJsUrlBind};
    PrJsHtmlEngineDesc engine{.binds = kBinds, .bindCount = 2, .console = nullptr, .context = this,
        .realmOpened = nullptr, .wait = waitForModule};
    engine_ = prJsHtmlEngineCreate(&engine);
    JS_SetInterruptHandler(JS_GetRuntime(prJsHtmlEngineContext(engine_)), scriptEnds, this);

    PrHtmlHost host = prHtmlHostDefault();
    host.context = this;
    host.fetcher = fetcher_;
    host.loaded = loaded;
    host.windowOpened = windowOpened;
    host.documentCommitted = documentCommitted;
    host.openWindow = openWindow;
    host.agent = agent_;
    host.font = font_;
    host.shaper = shaper_;
    host.images = images_;
    host.compress = compress_;
    host.localStorage = localStorage_;
    host.sessionStorage = sessionStorage_;
    host.now = desc_.now != nullptr ? clockNow : nullptr;
    host.wallNow = desc_.wallNow != nullptr ? clockWallNow : nullptr;
    PrHtmlHost scripted = prJsHtmlEngineHost(engine_, &host, PrJsHtmlScripting_Enabled);
    page_ = prHtmlPageCreate(&scripted);
    // The compositor's frame records the page's canvas fill (the board's own --bg), so the page is opaque over the
    // window's see-through background (the owner 2026-11-10: a see-through page is hard to read). It runs the page's
    // composited animations on the page's clock, as the page's own times are.
    PrLayoutCompositorDesc compositor{.context = this,
        .now = desc_.now != nullptr ? clockNow : +[](void*) { return prTimeMonotonicMilliseconds(); },
        .present = nullptr, .wantFrame = nullptr, .interval = 0, .canvasFilled = false};
    compositor_ = prLayoutCompositorCreate(&compositor);
    PrHtmlViewDesc view{.page = page_, .compositor = compositor_, .embed = 0, .jobBudget = 0, .updated = nullptr,
        .updatedContext = nullptr};
    view_ = prHtmlViewCreate(&view);
}

// The page's view, then the engine (its objects' finalizers reach the page's window), then the page, the agent and the
// network, as Prax's browser closes (tab.cpp TaskKind_Shutdown, main.cpp closeShared).
void PageView::closePage() {
    prHtmlViewDestroy(view_);
    prLayoutCompositorDestroy(compositor_);
    compositor_ = nullptr;
    prJsHtmlEngineDestroy(engine_);
    prHtmlPageDestroy(page_);
    prDomAgentDestroy(agent_);
    if (net_ != nullptr) {
        NetParts parts{fetcher_, network_, http_};
        if (nullNet_) {
            prNetNullRun(net_);
            destroyOnLoop(&parts);
        } else {
            prNetPostBlocking(net_, destroyOnLoop, &parts);
        }
        prTlsDestroy(tls_);
        prNetDestroy(net_);
    }
    prHtmlStorageProviderDestroy(localStorage_);
    prHtmlStorageProviderDestroy(sessionStorage_);
    prTaskPoolDestroy(storagePool_);
    prImageCodecSetDestroy(images_);
    prCompressCodecSetDestroy(compress_);
    prDrawListRelease(recorded_);
    prTextFontRelease(font_);
    prTextShaperDestroy(shaper_);
    prFontSetDestroy(fonts_);
}

void PageView::navigate() {
    load_ = Load::Loading;
    ownLoad_ = true;
    loadError_.clear();
    if (fetcher_ == nullptr) {
        load_ = Load::Failed;
        loadError_ = "cannot show the dashboard: this build has no network to fetch " + pageUrl_ + " with";
        std::fprintf(stderr, "nexus: %s\n", loadError_.c_str());
        retryAt_ = 1e300;
        return;
    }
    if (prHtmlPageNavigate(page_, sv(pageUrl_)) != PrStatus_Ok) {
        load_ = Load::Failed;
        loadError_ = "cannot show the dashboard: \"" + pageUrl_ + "\" is not an address; fix its `dashboard` line in "
            "nexus-server's config (~/.nexus/server/config)";
        std::fprintf(stderr, "nexus: %s\n", loadError_.c_str());
        retryAt_ = 1e300;
    }
}

int PageView::scriptEnds(JSContext*, void* context) { return static_cast<PageView*>(context)->turns_.stop.load() ? 1 : 0; }

bool PageView::waitForModule(void* context, double delay) {
    if (static_cast<PageView*>(context)->turns_.stop.load()) return false;
    // In steps, so that it ends soon after it is asked to.
    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(delay < 0 ? 1.0 : std::clamp(delay, 0.0, 10.0)));
    return true;
}

// The page's clocks are the desc's, with its context.
double PageView::clockNow(void* context) {
    const Desc& d = static_cast<const PageView*>(context)->desc_;
    return d.now(d.clockContext);
}

double PageView::clockWallNow(void* context) {
    const Desc& d = static_cast<const PageView*>(context)->desc_;
    return d.wallNow(d.clockContext);
}

// One gate for every request of the page's, whichever network answers: its document, its frames, scripts, sheets and
// pictures, and what its scripts fetch.
void PageView::request(void* context, PrFetchInterceptRequest* request) {
    const Desc& desc = static_cast<const PageView*>(context)->desc_;
    if (!page_may_ask(std::string_view(request->desc.url.data, request->desc.url.size))) {
        prFetchInterceptRequestFail(request, PrNetError_Blocked);
    } else if (desc.answer != nullptr) {
        desc.answer(desc.answerContext, request);
    } else {
        prFetchInterceptRequestPass(request);
    }
}

void PageView::loaded(void* context, PrHtmlPage*, PrStatus status) {
    PageView& b = *static_cast<PageView*>(context);
    b.dirty_ = true;
    const bool own = b.ownLoad_;
    b.ownLoad_ = false;
    if (status == PrStatus_Ok) {
        b.restoreScroll_ = true;
        b.load_ = Load::Loaded;
        b.loadError_.clear();
        if (own) {
            b.home_ = std::string(withoutFragment(b.pageUrl()));
        }
        return;
    }
    b.load_ = Load::Failed;
    const double retry = b.retrySeconds_.load();
    b.loadError_ = "cannot load the dashboard from " + b.pageUrl_ + ": " + statusName(status) + "; check that what "
        "serves it runs, and its `dashboard` line in nexus-server's config (~/.nexus/server/config); trying again "
        "every " + std::to_string(int(retry)) + " seconds";
    b.retryAt_ = b.frameTime_ + retry;
    std::fprintf(stderr, "nexus: %s\n", b.loadError_.c_str());
}

std::string PageView::pageUrl() const {
    if (page_ == nullptr) {
        return {};
    }
    PrHtmlWindow* window = prHtmlPageWindow(page_);
    PrDomDocument* document = window != nullptr ? prHtmlWindowDocument(window) : nullptr;
    return document != nullptr ? taken(prDomDocumentUrl(document)) : std::string();
}

// Each window the page opens (one per document) gets the board's click listener, in the bubbling phase: after the
// page's own listeners, which may cancel the click themselves, and before the link's activation follows it.
void PageView::windowOpened(void* context, PrHtmlPage* page) {
    PrHtmlWindow* window = prHtmlPageWindow(page);
    PrDomEventTarget* target = window != nullptr ? prHtmlWindowAsEventTarget(window) : nullptr;
    if (target == nullptr) {
        return;
    }
    const PrStringView click{"click", 5};
    PrDomEventListener listener{.invoke = linkClicked, .context = context, .identity = kLinkListener,
        .retain = nullptr, .release = nullptr};
    PrDomAddEventListenerOptions options = prDomAddEventListenerOptionsDefault(target, click);
    prDomEventTargetAddEventListener(target, click, &listener, &options);
}

// The window's thread opens it (frame). Prax asks only on the person's recent interaction with the page, which the ask
// uses up (html_page.h openWindow); a web address alone (url_opener.h web_link) is taken.
void PageView::openWindow(void* context, PrHtmlPage*, PrStringView url) {
    const std::string_view address(url.data != nullptr ? url.data : "", url.size);
    if (web_link(address)) static_cast<PageView*>(context)->opens_.emplace_back(address);
}

// A click the page has not canceled, on a link (the nearest a or area with an href on its path, which its activation
// follows) that would leave the board: canceled, and the link opens in the browser. Only a click the person made (a
// trusted event: not a script's click() or dispatchEvent) on a web address (web_link) opens it; any other click that
// would leave the board is canceled and opens nothing.
void PageView::linkClicked(void* context, PrDomEvent* event) {
    PageView& b = *static_cast<PageView*>(context);
    if (prDomEventDefaultPrevented(event)) {
        return;
    }
    PrDomEventTarget* path[kPathCapacity];
    const uint32_t count = std::min(prDomEventComposedPath(event, path, kPathCapacity), kPathCapacity);
    for (uint32_t i = 0; i < count; ++i) {
        if (prHtmlAnchorElementQuery(path[i]) == nullptr && prHtmlAreaElementQuery(path[i]) == nullptr) {
            continue;
        }
        const PrDomElement* link = prDomElementQuery(path[i]);
        if (prDomElementGetAttribute(link, PrStringView{"href", 4}).data == nullptr) {
            continue;
        }
        const std::string href = taken(prHtmlHyperlinkComponent(link, PrUrlComponent_Href));
        const PrStringView target = prDomElementGetAttribute(link, PrStringView{"target", 6});
        const std::string_view targetName = target.data != nullptr ? std::string_view(target.data, target.size) :
            std::string_view();
        if (link_leaves_page(href, b.pageUrl(), targetName)) {
            prDomEventPreventDefault(event);
            if (prDomEventIsTrusted(event) && web_link(href)) b.opens_.push_back(href);
        }
        return;
    }
}

// Prax opens the realm before installing the destination URL. Wait until the document commits,
// still before its scripts, so that we can check the actual page and the final address.
void PageView::documentCommitted(void* context, PrHtmlPage* page) {
    PageView& b = *static_cast<PageView*>(context);
    // Only the main document at this tab's configured HTTP(S) address. A redirect, a child frame
    // or an unrelated page navigation gets neither the script nor the sheet. No native bindings.
    if (page != b.page_) return;
    b.document_look_ = {};
    b.fit_ = {};
    PrUrl* url = nullptr;
    if (!web_link(b.pageUrl_) ||
        prUrlCreate(sv(b.pageUrl_), nullptr, PrCharset_Utf8, &url) != PrStatus_Ok) return;
    const auto address = taken(prUrlSerialize(url, PrUrlSerialization_ExcludeFragment));
    const auto& pin = b.requestedLook_.origin;
    const bool matches = pin.empty() || pin == taken(prUrlOrigin(url));
    prUrlDestroy(url);
    if (!matches || address.empty() || withoutFragment(b.pageUrl()) != address) return;
    JSContext* ctx = prJsHtmlEngineRealm(b.engine_, page);
    if (!ctx) return;
    b.document_look_ = b.requestedLook_;
    const auto& script = b.document_look_.script;
    if (b.document_look_.prelude) prJsHtmlEngineRun(ctx, sv(b.prelude_), PrStringView{"nexus:prelude", 13}, 1, 1);
    if (!script.empty()) prJsHtmlEngineRun(ctx, sv(script), PrStringView{"nexus:script", 12}, 1, 1);
}

void PageView::runTasks() {
    if (nullNet_) {
        prNetNullRun(net_);
    }
    if (prDomAgentRun(agent_, kTaskBudget)) {
        dirty_ = true;
    }
    if (nullNet_ && prNetNullRun(net_)) {
        dirty_ = true;
    }
}

PrDomElement* PageView::find(const std::string& selector) {
    PrDomDocument* document = page_ != nullptr ? prHtmlWindowDocument(prHtmlPageWindow(page_)) : nullptr;
    PrDomElement* element = nullptr;
    if (document == nullptr || selector.empty() ||
            prCssNodeQuerySelector(prDomDocumentAsNode(document), sv(selector), &element) != PrStatus_Ok) {
        return nullptr;
    }
    return element;
}

void PageView::addPageStyle() {
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page_));
    // The page owns its ids and its text: only what the profile names is changed, and a default label of the page's only
    // once it has loaded, while it is still that.
    for (const PageLook::Label& label : document_look_.labels) {
        if (!label.from.empty() && load_ != Load::Loaded) continue;
        PrDomElement* element = find(label.selector);
        if (element == nullptr) continue;
        const std::string says = taken(prDomNodeTextContent(prDomElementAsNode(element)));
        if (says != label.text && (label.from.empty() || says == label.from))
            prDomNodeSetTextContent(prDomElementAsNode(element), sv(label.text));
    }
    if (document_look_.style.empty() && document_look_.fit_selector.empty()) return;
    PrDomElement* head = document != nullptr ? prDomDocumentHead(document) : nullptr;
    if (head == nullptr || prDomNodeGetElementById(prDomDocumentAsNode(document), sv(kPageStyleId)) != nullptr) {
        return;
    }
    PrDomElement* style = nullptr;
    if (prDomElementCreate(document, PrStringView{"style", 5}, nullptr, &style) != PrStatus_Ok) {
        return;
    }
    prDomElementSetAttribute(style, PrStringView{"id", 2}, sv(kPageStyleId));
    prDomNodeSetTextContent(prDomElementAsNode(style), sv(page_style(document_look_, fit_)));
    prDomNodeAppendChild(prDomElementAsNode(head), prDomElementAsNode(style));
    prDomNodeRelease(prDomElementAsNode(style));
}

PanelFit PageView::measure_fit() {
    PanelFit fit;
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page_));
    if (document == nullptr) {
        return fit;
    }
    PrDomElement* spend = find(document_look_.fit_selector);
    if (spend == nullptr) {
        return fit;
    }
    // The top in the viewport, plus the page's scroll: the top in the document, wherever the page is scrolled.
    PrDomElement* scrolling = prCssDocumentScrollingElement(document);
    double scrolled = scrolling != nullptr ? prCssElementScrollTop(scrolling) : 0;
    PrDomRect box = prCssElementGetBoundingClientRect(spend);
    fit.top = box.y + scrolled;
    // The gaps to the blocks before and after it, as the page lays them out.
    if (PrDomElement* before = prDomNodePreviousElementSibling(prDomElementAsNode(spend))) {
        PrDomRect r = prCssElementGetBoundingClientRect(before);
        fit.gap = box.y - (r.y + r.height);
    }
    if (PrDomElement* after = prDomNodeNextElementSibling(prDomElementAsNode(spend))) {
        fit.below = prCssElementGetBoundingClientRect(after).y - (box.y + box.height);
    }
    return fit;
}

void PageView::fit_panel() {
    PanelFit fit = measure_fit();
    // Half a pixel either way is the same screen: no restyle, so a rounding never repaints in a loop. None of the
    // measures depends on the panel's height, and the gap below is at least the margin the style gives, so one restyle
    // settles them.
    if (std::fabs(fit.top - fit_.top) < 0.5 && std::fabs(fit.gap - fit_.gap) < 0.5 &&
            std::fabs(fit.below - fit_.below) < 0.5) {
        return;
    }
    fit_ = fit;
    PrDomDocument* document = prHtmlWindowDocument(prHtmlPageWindow(page_));
    PrDomElement* style = document != nullptr
        ? prDomNodeGetElementById(prDomDocumentAsNode(document), sv(kPageStyleId)) : nullptr;
    if (style == nullptr) {
        return;
    }
    prDomNodeSetTextContent(prDomElementAsNode(style), sv(page_style(document_look_, fit_)));
    dirty_ = true;
}

// Records the page at the pane's extent if it changed since the last paint.
void PageView::paint() {
    if (pageExtent_.x <= 0 || pageExtent_.y <= 0) {
        return;     // the pane has not been laid out yet
    }
    PrVec2 viewport{pageExtent_.x / pageZoom_, pageExtent_.y / pageZoom_};
    if (viewport.x != viewport_.x || viewport.y != viewport_.y || pageZoom_ != paintedZoom_) {
        prHtmlViewSetViewport(view_, viewport);
        viewport_ = viewport;
        paintedZoom_ = pageZoom_;
        dirty_ = true;
    }
    PrAppDisplay display = pageDisplay_;
    display.pixelRatio *= pageZoom_;
    prHtmlViewSetDisplay(view_, &display);
    if (!dirty_ || prHtmlPageIsRenderBlocked(page_)) {
        return;
    }
    addPageStyle();
    PrDrawList* list = prDrawListCreate();
    // Past an end, the page is drawn rubber-banded (scroll_glide.h): moved by how far past, over its own background.
    const float over = float(scroller_.overscroll());
    if (over != 0) {
        prDrawListRect(list, PrRect{0, 0, pageExtent_.x, pageExtent_.y},
            PrDrawPaint{.color = prColor16FromColor(canvas_)});
    }
    // The compositor's frame is in the display's pixels at the page's zoom (the view's pixel ratio, set above); the pane
    // is in px, so it is scaled back by the display's own ratio, leaving the zoom.
    const float ratio = pageDisplay_.pixelRatio > 0 ? pageDisplay_.pixelRatio : 1;
    prDrawListPushTransformAffine2(list, prAffine2Concat(prAffine2Translate(PrVec2{0, -over}),
        prAffine2Scale(PrVec2{1 / ratio, 1 / ratio})));
    prHtmlViewFlush(view_);
    canvas_ = prColorFromColor16(play(compositor_, list));
    prDrawListPopTransform(list);
    prDrawListFreeze(list);
    prDrawListRelease(recorded_);
    recorded_ = list;
    dirty_ = false;
    // The Cost breakdown's place as laid out in this paint: if it moved, the style is set again and the next step paints
    // the panel down to one gap above the bottom of the screen.
    if (!document_look_.fit_selector.empty()) fit_panel();
}

PrDomElement* PageView::scroller() {
    PrDomDocument* document = page_ != nullptr ? prHtmlWindowDocument(prHtmlPageWindow(page_)) : nullptr;
    return document != nullptr ? prCssDocumentScrollingElement(document) : nullptr;
}

namespace {

// Which way a key scrolls the page, as Prax's view scrolls by keys (html_view.cpp scrollByKey): -1 up, 1 down, 0 none.
int keyDirection(const PrAppEvent& e) {
    if ((e.modifiers & kPageOption) != 0) {
        return 0;
    }
    switch (e.keyboard.key) {
        case PrAppKey_Up: case PrAppKey_PageUp: case PrAppKey_Home: return -1;
        case PrAppKey_Down: case PrAppKey_PageDown: case PrAppKey_End: return 1;
        case ' ': return (e.modifiers & (kPageCommand | PrAppModifierFlag_Control)) != 0 ? 0 :
            (e.modifiers & PrAppModifierFlag_Shift) != 0 ? -1 : 1;
        default: return 0;
    }
}

// Up or Down, -1 or 1, else 0; with `plain`, only with no Command, Control or Option (which change what it does).
int arrowOf(const PrAppEvent& e, bool plain) {
    const PrAppModifierFlags chord = kPageCommand | PrAppModifierFlag_Control | kPageOption;
    if (plain && (e.modifiers & chord) != 0) {
        return 0;
    }
    return e.keyboard.key == PrAppKey_Up ? -1 : e.keyboard.key == PrAppKey_Down ? 1 : 0;
}

// A pan's phase from its scroll's: UIKit's recognizer begins, changes, ends, and then coasts as Momentum.
PanPhase panPhase(PrAppScrollPhase phase) {
    switch (phase) {
        case PrAppScrollPhase_Begin: return PanPhase::Begin;
        case PrAppScrollPhase_End: return PanPhase::End;
        case PrAppScrollPhase_Momentum: return PanPhase::Coast;
        default: return PanPhase::Drag;
    }
}

// The key as Prax's view reads it. Command-Up and Command-Down go to the top and the bottom; Prax reads Command as
// Super or Control, and ignores a key held with Alt, so where Command is Alt (Windows and Linux, kPageCommand) they
// reach it as Home and End.
PrAppEvent forPrax(const PrAppEvent& e) {
    PrAppEvent out = e;
    const bool keyEvent = e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp;
    if ((kPageCommand & PrAppModifierFlag_Alt) != 0 && keyEvent && (e.modifiers & kPageCommand) != 0 &&
        (e.keyboard.key == PrAppKey_Up || e.keyboard.key == PrAppKey_Down)) {
        out.keyboard.key = static_cast<PrAppKey>(e.keyboard.key == PrAppKey_Up ? PrAppKey_Home : PrAppKey_End);
        out.modifiers = static_cast<PrAppModifierFlags>(e.modifiers & ~kPageCommand);
    }
    return out;
}

} // namespace

// Keys and the wheel go through the scroller (scroll_glide.h), which gives each to Prax's view and moves the page where
// it went over the next frames; a trackpad's scroll and a press stop that motion where the page shows and go to the
// view as they are. With touch pans, a finger's pan (a scroll with a phase) goes to the scroller alone, which moves the
// page's own scroll as Safari's does on an iPad. Returns false for an event the page must not see (a held arrow's
// repeat).
bool PageView::scrollEvent(const PrAppEvent& event) {
    const PrAppEvent e = forPrax(event);
    PrDomElement* s = scroller();
    if (s == nullptr) {
        prHtmlViewEvent(view_, &e);
        return true;
    }
    PageScroll page(s, prHtmlPagePresentation(page_));
    auto apply = [&] { prHtmlViewEvent(view_, &e); };
    switch (e.kind) {
        case PrAppEventKind_KeyDown:
            return scroller_.keyDown(page, frameTime_, arrowOf(e, true), keyDirection(e), e.keyboard.repeat, apply);
        case PrAppEventKind_KeyUp:
            scroller_.keyUp(page, frameTime_, arrowOf(e, false));
            break;
        case PrAppEventKind_Scroll:
            if (e.scroll.unit == PrAppScrollUnit_Line) {
                // The notch reaches Prax's view as the pixels of its lines: a wheel by lines scrolls smoothly in the
                // view's compositor, out of the page's sight until it ends, and by pixels at once, so the page's scroll
                // says where it went and the glide moves it there.
                PrAppEvent pixels = e;
                pixels.scroll.unit = PrAppScrollUnit_Pixel;
                pixels.scroll.delta = prAppEventScrollPixels(&e, kPrAppScrollLineHeight);
                scroller_.wheel(page, frameTime_, e.scroll.delta.y > 0 ? 1 : e.scroll.delta.y < 0 ? -1 : 0,
                    [&] { prHtmlViewEvent(view_, &pixels); });
                return true;
            }
            if (touchPans_.load() && e.scroll.phase != PrAppScrollPhase_None && e.scroll.unit == PrAppScrollUnit_Pixel) {
                scroller_.pan(page, frameTime_, panPhase(e.scroll.phase), e.scroll.delta.y);
                return true;
            }
            scroller_.interrupt(page, frameTime_);
            break;
        case PrAppEventKind_PointerDown:
            scroller_.interrupt(page, frameTime_);
            break;
        default:
            break;
    }
    apply();
    return true;
}

// The page leaves the screen: its scroll goes where it was going, and a held arrow stops.
void PageView::endScroll() {
    if (PrDomElement* s = scroller(); s != nullptr && scroller_.busy()) {
        PageScroll page(s, prHtmlPagePresentation(page_));
        scroller_.hide(page, frameTime_);
        dirty_ = true;
    }
}

} // namespace nexus::app::window_prax
