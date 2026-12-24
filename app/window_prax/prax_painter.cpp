#include "prax_painter.h"

#include "app/engine/press_owner.h"
#include "core/interface/interface.h"
#include "prax_window.h"

#include <cmath>
#include <memory>
#include <string>
#include <utility>

namespace nexus::app::window_prax {

namespace {

class PraxPainter final : public engine::WindowPainter {
    using Owner = engine::PressOwner::Owner;

public:
    bool show(const std::string& theme_json, const std::string& view_json, std::string& error) override {
        if (!window_->ready()) {
            error = "Prax gave no window";
            return false;
        }
        // The tree is checked first and put in force last, so that a refused theme or tree leaves both as they were.
        if (!window_->read_tree(view_json, error) || !window_->set_theme(theme_json, error)) return false;
        window_->commit_tree();
        return true;
    }

<<<<<<< HEAD
    bool key(const engine::WindowKey& e, double time_s, engine::WindowPointerResult& result) override {
        result = {};
        if (!painted_ || !window_ || !window_->focused_tab()) return false;
        using Kind = engine::WindowKey::Kind;
        if (e.kind == Kind::Other) return false;
        if (e.repeated) return true;
        PraxWindow::Key key = PraxWindow::Key::Left;
        switch (e.kind) {
        case Kind::Left: key = PraxWindow::Key::Left; break;
        case Kind::Right: key = PraxWindow::Key::Right; break;
        case Kind::Other: break;
        }
        window_->key(key);
        std::string error;
        if (window_->refresh(time_s, error)) result.chosen_tab = window_->chosen_tab();
        if (!result.chosen_tab && (e.kind == Kind::Left || e.kind == Kind::Right) && call_view_) {
            // At the strip's end the kit stops; the game says where the key goes (its tab_navigation_wrap).
            std::string json;
            const char* name = e.kind == Kind::Left ? "\"left\"" : "\"right\"";
            if (call_view_(view_module_, "strip_key", "[" + state_ + "," + name + "," + layer_ + "]", json)) {
                jl::JsonValue value;
                std::string why;
                if (jl::parse_json(json, value, why)) {
                    if (const auto* object = value.as_object()) {
                        const auto select = object->find("select");
                        if (select != object->end() && select->second.as_string() != nullptr) {
                            result.chosen_tab = *select->second.as_string();
                        }
                    }
                }
            }
=======
    bool paint(const engine::WindowPaint& f, Events& events, std::string& error) override {
        if (f.rgba == nullptr || f.width_px == 0 || f.height_px == 0) {
            error = "nothing to paint";
            return false;
        }
        const float scale = f.scale > 0.0f ? f.scale : 1.0f;
        window_->set_scale(scale);
        window_->set_facts(f.facts);
        window_->set_edits(f.edits);
        window_->set_legacy(f.legacy);
        const bool ran = window_->run(f.time_s, static_cast<float>(f.width_px) / scale,
                                     static_cast<float>(f.height_px) / scale, error);
        window_->set_legacy({});   // its pixels are the caller's, and good for this call alone
        take(events);
        if (!ran || !window_->render(pixels_, error)) return false;
        if (pixels_.width_px != f.width_px || pixels_.height_px != f.height_px) {
            error = "the frame came out in another size than asked";
            return false;
>>>>>>> 2a1f3f3e0632cbff1bd640c89f00bbfdd81c6fd9
        }
        f.rgba->swap(pixels_.rgba);
        return true;
    }

<<<<<<< HEAD
    void blur() override {
        if (window_) window_->blur();
    }

    void drop(double time_s) override {
        if (window_ && (owner_ == Owner::Painter || hovering_)) {
            window_->pointer(owner_ == Owner::Painter ? PraxWindow::Pointer::Cancel : PraxWindow::Pointer::Leave, -1.0f,
                             -1.0f);
            std::string error;
            (void)window_->refresh(time_s, error);
        }
        if (window_) window_->blur();
        owner_ = Owner::None;
        hovering_ = false;
        painted_ = false;
        press_tab_.reset();
    }

    bool cancel(double time_s, bool covered) override {
        const bool held = owner_ == Owner::Painter;
        if (window_ && (held || hovering_)) {
            window_->pointer(held ? PraxWindow::Pointer::Cancel : PraxWindow::Pointer::Leave, -1.0f, -1.0f);
            std::string error;
            (void)window_->refresh(time_s, error);
        }
        if (held || covered) owner_ = Owner::None;
        hovering_ = false;
        press_tab_.reset();
        return held;
    }

    bool pointer(const engine::WindowPointer& e, double time_s, engine::WindowPointerResult& result) override {
        result = {};
        using Kind = engine::WindowPointer::Kind;
        const bool inside = painted_ && e.x >= band_x0_ && e.y >= band_y0_ && e.x < band_x1_ && e.y < band_y1_;
=======
    bool input(const core::interface::Input& e, double time_s, Events& events) override {
        using core::interface::InputKind;
        const bool taken = window_->offer(e);
>>>>>>> 2a1f3f3e0632cbff1bd640c89f00bbfdd81c6fd9
        switch (e.kind) {
        case InputKind::pointer_down: {
            const bool page = !taken && window_->on_legacy(e.x, e.y);
            if (e.button != 0) return other_button(e, taken, page, time_s, events);
            const auto route = press_.down(taken, page);
            // A press on the hand-drawn window takes the keyboard from this one.
            if (route.to == Owner::Page) window_->blur();
            return carry_out(route, e, time_s, events);
        }
        case InputKind::pointer_move:
            return carry_out(press_.move(taken, !taken && window_->on_legacy(e.x, e.y)), e, time_s, events);
        case InputKind::pointer_up:
            if (e.button != 0) return other_button(e, taken, !taken && window_->on_legacy(e.x, e.y), time_s, events);
            [[fallthrough]];
        case InputKind::pointer_cancel:
            return carry_out(press_.up(taken, !taken && window_->on_legacy(e.x, e.y)), e, time_s, events);
        case InputKind::scroll:
            return other_button(e, taken, !taken && window_->on_legacy(e.x, e.y), time_s, events);
        case InputKind::key_up:
            if (!taken && !window_->keyboard(e)) return pass(events);
            if (!taken) window_->push(e);
            return settle(time_s, events);
        case InputKind::key_down:
        case InputKind::text: return taken ? settle(time_s, events) : pass(events);
        case InputKind::focus:
        case InputKind::resize: return false;
        }
        return false;
    }

    bool focused_input(const core::interface::Input& e, double time_s, Events& events) override {
        if (!window_->keyboard(e)) return false;
        window_->push(e);
        return settle(time_s, events);
    }

    bool holds_press() const override { return press_.held(); }

    void cancel(double time_s, bool blur) override {
        const bool held = press_.held();
        const bool hovered = press_.cancel().leave;
        if (held) {
            core::interface::Input cancelled;
            cancelled.kind = core::interface::InputKind::pointer_cancel;
            cancelled.x = cancelled.y = -1.0f;
            (void)window_->offer(cancelled);
            window_->push(cancelled);
        }
        if (held || hovered) {
            window_->leave();
            std::string error;
            (void)window_->refresh(time_s, error);
        }
        if (blur) window_->blur();
    }

    void forget() override {
        window_ = std::make_unique<PraxWindow>(1.0f);
        press_ = {};
    }

    engine::WindowOutput output() const override { return window_->output(); }

    bool wants_frame(double time_s) const override { return window_->wants_frame(time_s); }

private:
<<<<<<< HEAD
    enum class Owner : std::uint8_t { None, Painter, Other };

    // The game's frame for this paint. A layer that does not resolve is drawn as the last good layer (never the
    // defaults); a frame that fails to run is drawn as the last good tree, with its error in the game's words.
    bool frame_of(const engine::WindowPaint& f, GameFrame& out, std::string& error) {
        const std::string layer = f.layer_json.empty() ? "{}" : f.layer_json;
        std::string json;
        std::string used = layer;
        bool ok = f.call_view(f.view_module, "frame", "[" + f.state_json + "," + layer + "]", json);
        if (!ok && !last_layer_.empty() && last_layer_ != layer) {
            used = last_layer_;
            ok = f.call_view(f.view_module, "frame", "[" + f.state_json + "," + used + "]", json);
        }
        std::string failure;
        if (!ok) {
            failure = json;
        } else if (read_frame(json, out, failure)) {
            last_layer_ = used;
            last_ = out;
            if (!f.script_error.empty()) with_error(f, out, f.script_error, used);
            return true;
        }
        if (last_.view.empty()) {
            error = failure;
            return false;
        }
        out = last_;
        error = failure;   // the last good band is drawn, and the caller hears why
        with_error(f, out, failure, last_layer_.empty() ? "{}" : last_layer_);
        return true;
=======
    // Does what the press's owner says (press_owner.h). Whether the window took the input.
    bool carry_out(engine::PressOwner::Route route, const core::interface::Input& e, double time_s, Events& events) {
        if (route.leave) window_->leave();
        if (route.to == Owner::Kit) window_->push(e);
        if (route.to != Owner::Page) return settle(time_s, events);
        if (route.leave) (void)settle(time_s, events);
        return pass(events);
>>>>>>> 2a1f3f3e0632cbff1bd640c89f00bbfdd81c6fd9
    }

    // An input that holds nothing: another button, or a scroll.
    bool other_button(const core::interface::Input& e, bool taken, bool page, double time_s, Events& events) {
        if (page) return pass(events);
        if (!taken) window_->push(e);
        return settle(time_s, events);
    }

    // Not the window's; what the elements said meanwhile still is.
    bool pass(Events& events) {
        take(events);
        return false;
    }

    void take(Events& events) {
        for (auto& event : window_->take_events()) events.push_back(std::move(event));
    }

    // The window takes the input now, on the input, not on the next frame (v1: every visual change driven by input
    // happens on the input event).
    bool settle(double time_s, Events& events) {
        std::string error;
        (void)window_->refresh(time_s, error);
        take(events);
        return true;
    }

    std::unique_ptr<PraxWindow> window_ = std::make_unique<PraxWindow>(1.0f);
    Pixels pixels_;
    engine::PressOwner press_;
};

}  // namespace

std::shared_ptr<engine::WindowPainter> make_prax_painter() { return std::make_shared<PraxPainter>(); }

engine::WindowPainter* new_prax_painter() { return new PraxPainter(); }

}  // namespace nexus::app::window_prax
