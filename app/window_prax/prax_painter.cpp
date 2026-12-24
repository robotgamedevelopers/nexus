#include "prax_painter.h"

#include "core/interface/interface.h"
#include "prax_window.h"

#include <cmath>
#include <memory>
#include <string>
#include <utility>

namespace nexus::app::window_prax {

namespace {

class PraxPainter final : public engine::WindowPainter {
public:
    bool show(const std::string& theme_json, const std::string& view_json, std::string& error) override {
        if (!window_.ready()) {
            error = "Prax gave no window";
            return false;
        }
        // The tree is checked first and put in force last, so that a refused theme or tree leaves both as they were.
        if (!window_.read_tree(view_json, error) || !window_.set_theme(theme_json, error)) return false;
        window_.commit_tree();
        return true;
    }

    bool paint(const engine::WindowPaint& f, Events& events, std::string& error) override {
        if (f.rgba == nullptr || f.width_px == 0 || f.height_px == 0) {
            error = "nothing to paint";
            return false;
        }
        const float scale = f.scale > 0.0f ? f.scale : 1.0f;
        window_.set_scale(scale);
        window_.set_facts(f.facts);
        window_.set_legacy(f.legacy);
        const bool ran = window_.run(f.time_s, static_cast<float>(f.width_px) / scale,
                                     static_cast<float>(f.height_px) / scale, error);
        window_.set_legacy({});   // its pixels are the caller's, and good for this call alone
        take(events);
        if (!ran || !window_.render(pixels_, error)) return false;
        if (pixels_.width_px != f.width_px || pixels_.height_px != f.height_px) {
            error = "the frame came out in another size than asked";
            return false;
        }
        f.rgba->swap(pixels_.rgba);
        return true;
    }

    bool input(const core::interface::Input& e, double time_s, Events& events) override {
        using core::interface::InputKind;
        const bool taken = window_.offer(e);
        switch (e.kind) {
        case InputKind::pointer_down:
            if (!taken && window_.on_legacy(e.x, e.y)) {
                if (e.button == 0) owner_ = Owner::Other;
                leave(time_s, events);
                window_.blur();   // a press on the hand-drawn window takes the keyboard from this one
                return false;
            }
            if (e.button == 0) owner_ = taken ? Owner::Element : Owner::Kit;
            if (!taken) window_.push(e);
            return settle(time_s, events);
        case InputKind::pointer_move:
            if (owner_ == Owner::Other) return false;
            if (window_.take_press_to_kit()) owner_ = Owner::Kit;
            if (taken || owner_ == Owner::Element) return settle(time_s, events);
            if (owner_ == Owner::None && window_.on_legacy(e.x, e.y)) {
                leave(time_s, events);
                return false;
            }
            hovering_ = true;
            window_.push(e);
            return settle(time_s, events);
        case InputKind::pointer_up:
        case InputKind::pointer_cancel: {
            const Owner owner = e.button == 0 ? std::exchange(owner_, Owner::None) : owner_;
            if (owner == Owner::Other) return false;
            if (!taken && owner == Owner::None && window_.on_legacy(e.x, e.y)) return false;
            if (!taken && owner != Owner::Element) window_.push(e);
            return settle(time_s, events);
        }
        case InputKind::scroll:
            if (!taken && window_.on_legacy(e.x, e.y)) return false;
            if (!taken) window_.push(e);
            return settle(time_s, events);
        case InputKind::key_up:
            if (!taken && !window_.has_keyboard()) return false;
            if (!taken) window_.push(e);
            return settle(time_s, events);
        case InputKind::key_down:
        case InputKind::text:
            if (taken) return settle(time_s, events);
            take(events);
            return false;
        case InputKind::focus:
        case InputKind::resize: return false;
        }
        return false;
    }

    bool focused_input(const core::interface::Input& e, double time_s, Events& events) override {
        if (!window_.has_keyboard()) return false;
        window_.push(e);
        return settle(time_s, events);
    }

    bool cancel(double time_s, bool blur) override {
        const bool held = owner_ == Owner::Kit || owner_ == Owner::Element;
        owner_ = Owner::None;
        if (held) {
            core::interface::Input cancelled;
            cancelled.kind = core::interface::InputKind::pointer_cancel;
            cancelled.x = cancelled.y = -1.0f;
            (void)window_.offer(cancelled);
            window_.push(cancelled);
        }
        Events nothing;   // a cancelled press chooses nothing
        if (held || hovering_) {
            hovering_ = false;
            window_.leave();
            (void)settle(time_s, nothing);
        }
        if (blur) window_.blur();
        return held;
    }

    bool wants_frame(double time_s) const override { return window_.wants_frame(time_s); }

private:
    // Who has the press being held: no one, the hand-drawn window, one element (its event() took it), or Prax's kit.
    enum class Owner : std::uint8_t { None, Other, Element, Kit };

    void take(Events& events) {
        for (auto& event : window_.take_events()) events.push_back(std::move(event));
    }

    // The window takes the input now, on the input, not on the next frame (v1: every visual change driven by input
    // happens on the input event).
    bool settle(double time_s, Events& events) {
        std::string error;
        (void)window_.refresh(time_s, error);
        take(events);
        return true;
    }

    void leave(double time_s, Events& events) {
        if (!hovering_) return;
        hovering_ = false;
        window_.leave();
        (void)settle(time_s, events);
    }

    PraxWindow window_{1.0f};
    Pixels pixels_;
    bool hovering_ = false;
    Owner owner_ = Owner::None;
};

}  // namespace

std::shared_ptr<engine::WindowPainter> make_prax_painter() { return std::make_shared<PraxPainter>(); }

engine::WindowPainter* new_prax_painter() { return new PraxPainter(); }

}  // namespace nexus::app::window_prax
