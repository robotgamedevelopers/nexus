#include "html_page.h"

#include "app/window_prax/page/page_view.h"
#include "place.h"

#include "pr/kit_box.h"
#include "pr/layout_query.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

namespace {

struct Spec {
    std::string url, id;
    PageLook look;
    bool shown = false, held = false, background = true;
    double home = 0, reload = 0, retry_seconds = 10, zoom = 1;
    window::ScrollTuning scroll;
    Element* failed = nullptr;
    PlaceSpec place;
};

class HtmlPage final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        std::optional<bool> shown, held, background, prelude;
        std::optional<double> home, reload, retry, zoom;
        PageLook& look = next_.look;
        if (!r.text(node, "url", next_.url, where) || !r.text(node, "id", next_.id, where) ||
            !r.flag(node, "shown", shown, where) || !r.flag(node, "held", held, where) ||
            !r.flag(node, "background_updates", background, where) || !r.flag(node, "prelude", prelude, where) ||
            !r.number(node, "home", 0, 1e15, home, where) || !r.number(node, "reload", 0, 1e15, reload, where) ||
            !r.number(node, "zoom", 0.1, 8, zoom, where) || !r.number(node, "retry_seconds", 0, 1e9, retry, where) || !r.text(node, "style", look.style, where) ||
            !r.text(node, "script", look.script, where) || !r.text(node, "origin", look.origin, where) ||
            !r.text(node, "fit_selector", look.fit_selector, where) || !r.text(node, "fit_open", look.fit_open, where) ||
            !r.text(node, "fit_style", look.fit_style, where) || !r.text(node, "wait_child", look.wait_child, where) ||
            !r.text(node, "wait_if", look.wait_if, where) || !read_labels(r, node, where) ||
            !read_scroll(r, node, where) || !next_.place.read(r, node, where)) {
            return false;
        }
        if (!next_.url.empty() && !web_link(next_.url)) return r.fail(where + ".url is not a web address");
        next_.shown = shown.value_or(false) && !next_.url.empty();
        next_.held = held.value_or(false);
        next_.background = background.value_or(true);
        look.prelude = prelude.value_or(false);
        next_.home = home.value_or(0);
        next_.reload = reload.value_or(0);
        next_.retry_seconds = retry.value_or(10);
        next_.zoom = zoom.value_or(1);
        if (const auto* failed = Reader::field(node, "failed")) {
            next_.failed = r.child(*failed, where + ".failed");
            if (next_.failed == nullptr) return false;
        }
        return true;
    }

    void commit() override {
        spec_ = std::move(next_);
        if (page_ == nullptr) return;
        if (spec_.shown) offer();
        if (spec_.url.empty()) return;
        if (spec_.home != home_) page_->home();
        if (spec_.reload != reload_) page_->reload();
        count();
        settings();
    }

    void declare(Frame& f, PrLayoutNode parent) override {
        if (page_ == nullptr) {
            if (spec_.url.empty()) return;
            make(f);
        }
        if (f.serial != stepped_) {
            stepped_ = f.serial;
            PrAppDisplay display = prAppDisplayDefault();
            display.pixelRatio = f.scale;
            page_->frame(f.time_s, display);
            for (const auto& url : page_->take_opens()) {
                f.emit("{\"kind\":\"link\",\"key\":" + jl::json_escape(given_key()) + ",\"url\":" + jl::json_escape(url) + "}");
            }
        }
        box_ = kPrLayoutNodeNone;
        if (!spec_.shown) {
            page_->hidden();
            return;
        }
        PrKitBoxStyle style{};
        style.direction = PrKitDirection_Column;
        style.overflow = PrKitOverflow_Clip;
        style.place = spec_.place.kit;
        const PrLayoutNode box = prKitBox(f.kit, parent, PrKitBox{.key = ui_key(), .disabled = false}, style);
        f.remember(given_key(), box);
        // The box takes the room its place gives it; the page is laid out at the box's extent from the last layout.
        if (extent_.x < 1 || extent_.y < 1) extent_ = PrVec2{f.width, f.height};
        if (!was_shown_) page_->prepare(extent_);   // the latest it has is drawn at once, before any answer from outside
        was_shown_ = true;
        std::string problem;
        if (!page_->show(f.kit, box, extent_, &problem) && page_->loadFailed() && spec_.failed != nullptr) {
            f.declare(*spec_.failed, box);
        }
        box_ = box;
    }

    void laid_out(Frame& f) override {
        if (box_ == kPrLayoutNodeNone) {
            was_shown_ = false;
            return;
        }
        const PrRect r = f.bounds(box_);
        const PrVec2 now{r.right - r.left, r.bottom - r.top};
        if (now.x < 1 || now.y < 1 || (now.x == extent_.x && now.y == extent_.y)) return;
        extent_ = now;
        f.again();
    }

    engine::KeyHolder key_part() const override { return engine::KeyHolder::Page; }
    bool keys_open(const Frame&) const override { return box_ != kPrLayoutNodeNone; }

    // Held (a card stands over the window, or its server is lost), the page is told nothing: no key, no release of one.
    // But the end of a press it had: a drag must not go on under the bare pointer once the card is gone.
    bool event(Frame& f, const PrAppEvent& e) override {
        if (box_ == kPrLayoutNodeNone) return false;
        if (spec_.held) return e.kind == PrAppEventKind_PointerUp && page_->event(e);
        switch (e.kind) {
        case PrAppEventKind_KeyDown:
            // The window's bindings come before the page (typed, below); one of its own ends a held arrow's scrolling.
            if (route_page_event(e, false, false) == PageRoute::Window) (void)page_->event(e);
            return false;
        case PrAppEventKind_Text:
        case PrAppEventKind_Paste:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd: return false;
        case PrAppEventKind_KeyUp:
            // Only of a key whose press it had: the Return that sent a secret comes up when its card is gone.
            return std::erase(down_, e.keyboard.key) != 0 && keyed(e);
        case PrAppEventKind_PointerDown:
        case PrAppEventKind_Scroll: {
            PrVec2 at{};
            if (!prAppEventPosition(&e, &at) || !on_top(f, at)) return false;   // something lies over the page there
            return page_->event(e);
        }
        default: return page_->event(e);
        }
    }

    bool typed(Frame&, const PrAppEvent& e) override {
        if (box_ == kPrLayoutNodeNone || spec_.held || route_page_event(e, false, false) != PageRoute::Page) return false;
        // Core says what an input method composes and then the text it came to, or nothing more for one given up; the
        // page's own fields wait for a CompositionEnd, and take no other key until it comes.
        if (e.kind == PrAppEventKind_CompositionUpdate) {
            composing_ = true;
        } else if (e.kind == PrAppEventKind_Text) {
            // Text no key press brought (core gives a long one in pieces, and an emoji picker's comes with none) is
            // dropped by the page's view, but not as what a composition came to: so it is said as one.
            if (!keyed_ && !composing_) {
                PrAppEvent update = e;
                update.kind = PrAppEventKind_CompositionUpdate;
                (void)page_->event(update);
                composing_ = true;
            }
            keyed_ = false;
            end_composition(e.input.text);
        } else if (e.kind == PrAppEventKind_Paste || (e.kind == PrAppEventKind_KeyDown && !e.keyboard.composing)) {
            end_composition({});
        }
        // A page reads a printable key's value from its text, which core sends apart, after the press.
        const PrAppKey key = e.keyboard.key;
        if (e.kind == PrAppEventKind_KeyDown && !e.keyboard.composing) keyed_ = true;
        if (e.kind == PrAppEventKind_KeyDown && std::find(down_.begin(), down_.end(), key) == down_.end()) down_.push_back(key);
        if (e.kind == PrAppEventKind_KeyDown) return keyed(e);
        return page_->event(e);
    }

    void let_go(Frame&) override {
        if (page_ == nullptr) return;
        end_composition({});
        down_.clear();
        page_->letGo();
    }

    bool wants_frame(double now_s) const override { return page_ != nullptr && page_->wants_frame(now_s); }

private:
    // A press or a release with the character of its key, which a page reads as its value: core sends it apart, after the
    // press, and with no release.
    bool keyed(const PrAppEvent& e) {
        const PrAppKey key = e.keyboard.key;
        if (e.keyboard.text.size != 0 || key <= 0x20 || key >= 0x7f) return page_->event(e);
        const bool letter = key >= 'A' && key <= 'Z';
        const bool upper = ((e.modifiers & PrAppModifierFlag_Shift) != 0) != ((e.modifiers & PrAppModifierFlag_CapsLock) != 0);
        const char value = static_cast<char>(letter && !upper ? key + 0x20 : key);
        PrAppEvent said = e;
        said.keyboard.text = PrStringView{&value, 1};
        return page_->event(said);   // which keeps a copy of it
    }

    void end_composition(PrStringView text) {
        if (!std::exchange(composing_, false)) return;
        PrAppEvent end{};
        end.kind = PrAppEventKind_CompositionEnd;
        end.input.text = text;
        (void)page_->event(end);
    }

    static bool read_labels(Reader& r, const JsonValue& node, const std::string& where, PageLook& look) {
        const auto* list = Reader::field(node, "labels");
        if (list == nullptr) return true;
        const auto* labels = list->as_array();
        if (labels == nullptr) return r.fail(where + ".labels is not a list");
        for (std::size_t i = 0; i < labels->size(); ++i) {
            const std::string at = where + ".labels[" + std::to_string(i) + "]";
            PageLook::Label label;
            if (!r.text((*labels)[i], "selector", label.selector, at) || !r.text((*labels)[i], "text", label.text, at) ||
                !r.text((*labels)[i], "from", label.from, at)) {
                return false;
            }
            look.labels.push_back(std::move(label));
        }
        return true;
    }
    bool read_labels(Reader& r, const JsonValue& node, const std::string& where) {
        return read_labels(r, node, where, next_.look);
    }

    bool read_scroll(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* scroll = Reader::field(node, "scroll");
        if (scroll == nullptr) return true;
        const std::string at = where + ".scroll";
        window::ScrollTuning& t = next_.scroll;
        const auto value = [&](const char* name, double lo, double hi, double& out) {
            std::optional<double> v;
            if (!r.number(*scroll, name, lo, hi, v, at)) return false;
            out = v.value_or(out);
            return true;
        };
        // Ranges that keep every curve finite.
        return value("coast_decay_per_ms", 0.5, 0.99999, t.coast_decay_per_ms) &&
               value("hold_pixels_per_second", 0, 1e6, t.hold_pixels_per_second) &&
               value("hold_tap_seconds", 0, 60, t.hold_tap_seconds) && value("spring_omega", 0.1, 1000, t.spring_omega) &&
               value("bump_pixels", 0, 1e4, t.bump_pixels) &&
               value("rubber_band_coefficient", 0.001, 100, t.rubber_band_coefficient) &&
               value("settle_pixels", 0.001, 1000, t.settle_pixels) && value("settle_speed", 0.001, 1e6, t.settle_speed) &&
               value("coast_max_seconds", 0.01, 60, t.coast_max_seconds) &&
               value("spring_max_seconds", 0.01, 60, t.spring_max_seconds);
    }

    void make(Frame& f) {
        PageView::Desc desc;
        desc.fonts = f.fonts;
        desc.initialExtent = PrVec2{f.width, f.height};
        const std::string home = f.facts().home();
        if (!home.empty()) desc.storageDirectory = home + "/dashboard-storage";
        if (f.page_host != nullptr) {
            desc.answer = f.page_host->answer;
            desc.answerContext = f.page_host->answer_context;
            desc.now = f.page_host->now;
            desc.wallNow = f.page_host->wall_now;
            desc.clockContext = f.page_host->clock_context;
        }
        page_ = std::make_unique<PageView>(desc);
        offer();
        count();
        settings();
    }

    void offer() { page_->offer(spec_.url, spec_.id, spec_.look); }

    void count() {
        home_ = spec_.home;
        reload_ = spec_.reload;
    }

    void settings() {
        page_->setBackgroundUpdates(spec_.background);
        page_->setRetrySeconds(spec_.retry_seconds);
        page_->setScrollStyle(spec_.scroll);
        page_->setTextScale(static_cast<float>(spec_.zoom));
        page_->hold(spec_.held);
    }

    bool on_top(const Frame& f, PrVec2 at) const {
        PrLayoutNode top = kPrLayoutNodeNone;
        if (prLayoutTreeHitTest(f.tree, prLayoutVecFromPx(at), &top, 1) == 0) return false;
        for (; top != kPrLayoutNodeNone; top = prLayoutNodeParent(f.tree, top)) {
            if (top == box_) return true;
        }
        return false;
    }

    Spec spec_, next_;
    std::unique_ptr<PageView> page_;
    double home_ = 0, reload_ = 0;              // the counts already carried out
    std::uint64_t stepped_ = 0;                 // the frame the page was last told of
    PrLayoutNode box_ = kPrLayoutNodeNone;      // the last round's; none while it does not show
    PrVec2 extent_{};
    bool was_shown_ = false;
    std::vector<PrAppKey> down_;                // the keys whose press the page had, and not yet their release
    bool keyed_ = false;                        // a key was pressed since the last text
    bool composing_ = false;                    // the page was given a composition that has not ended
};

}  // namespace

std::unique_ptr<Element> make_html_page() { return std::make_unique<HtmlPage>(); }

}  // namespace nexus::app::window_prax
