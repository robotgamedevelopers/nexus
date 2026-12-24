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
    explicit PraxPainter(const PageHost* pages) : pages_(pages) { window_->set_page_host(pages_); }

    bool show(const std::string& theme_json, const std::string& view_json, std::string& error) override {
        if (!window_->ready()) {
            error = "Prax gave no window";
            return false;
        }
        // The tree is checked first and put in force last, so that a refused theme or tree leaves both as they were.
        if (!window_->read_tree(view_json, error) || !window_->set_theme(theme_json, error)) return false;
        window_->commit_tree();
        theme_ = theme_json;
        view_ = view_json;
        return true;
    }

    bool draws_on_gpu() override {
        if (!std::exchange(tried_gpu_, true)) {
            auto window = std::make_unique<PraxWindow>(1.0f, true);
            gpu_ = window->on_gpu();
            if (gpu_) take_over(std::move(window));
        }
        return gpu_;
    }

    bool paint(const engine::WindowPaint& f, Events& events, std::string& error) override {
        if ((f.rgba == nullptr && f.surface == nullptr) || f.width_px == 0 || f.height_px == 0) {
            error = "nothing to paint";
            return false;
        }
        // The device that draws is part of the window (its fonts' and pictures' textures are on it).
        if (window_->on_gpu() != (f.surface != nullptr)) take_over(std::make_unique<PraxWindow>(1.0f, f.surface != nullptr));
        if (f.surface != nullptr && !window_->on_gpu()) return lose_gpu("the GPU gave no renderer", error);
        const float scale = f.scale > 0.0f ? f.scale : 1.0f;
        window_->set_display(f.headroom, f.potential_headroom);
        window_->set_system(f.system);
        window_->set_last_input(f.last_input_s);
        window_->set_scale(scale);
        window_->set_facts(f.facts);
        window_->set_edits(f.edits);
        window_->set_legacy(f.legacy);
        const bool ran = window_->run(f.time_s, static_cast<float>(f.width_px) / scale,
                                     static_cast<float>(f.height_px) / scale, error);
        window_->set_legacy({});   // its pixels are the caller's, and good for this call alone
        take(events);
        if (!ran) return false;
        if (f.surface != nullptr) {
            return window_->render_to(*f.surface, error) || lose_gpu(error, error);
        }
        if (!window_->render(pixels_, error)) return false;
        if (pixels_.width_px != f.width_px || pixels_.height_px != f.height_px) {
            error = "the frame came out in another size than asked";
            return false;
        }
        f.rgba->swap(pixels_.rgba);
        return true;
    }

    bool input(const core::interface::Input& e, double time_s, Events& events) override {
        using core::interface::InputKind;
        window_->set_time(time_s);
        const bool taken = window_->offer(e);
        switch (e.kind) {
        case InputKind::pointer_down: {
            const bool page = !taken && window_->on_legacy(e.x, e.y);
            if (e.button != 0) return other_button(e, taken, page, time_s, events);
            const auto route = press_.down(taken, page);
            // A press on the hand-drawn window takes the keyboard from this one.
            if (route.to == Owner::Page) window_->blur();
            return carry_out(route, e, time_s, events);
        }
        case InputKind::pointer_move: {
            const auto route = press_.move(taken, !taken && window_->on_legacy(e.x, e.y));
            // The element that held the press has given it, and this move, to the kit.
            if (window_->take_press_to_kit()) press_.give_to_kit();
            return carry_out(route, e, time_s, events);
        }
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
        case InputKind::paste:
        case InputKind::text: return taken ? settle(time_s, events) : pass(events);
        case InputKind::pointer_leave: {
            // Nothing is hovered any more; the hand-drawn window hears of it too.
            window_->leave();
            (void)settle(time_s, events);
            return false;
        }
        case InputKind::drop:
        case InputKind::focus:
        case InputKind::resize: return false;
        }
        return false;
    }

    bool focused_input(const core::interface::Input& e, double time_s, Events& events) override {
        keeps_text_ = false;
        if (!window_->typed(e)) {
            if (!window_->keyboard(e)) return false;
            keeps_text_ = window_->keeps_text(e);   // asked before the key is carried out, which may take its element away
            window_->push(e);
        }
        return settle(time_s, events);
    }

    engine::KeysOpen keys_open() const override { return window_->keys_open(); }
    void keys_go_to(engine::KeyHolder holder) override {
        keys_ = holder;
        window_->keys_go_to(holder);
    }

    bool keeps_text() const override { return keeps_text_; }

    bool holds_press() const override { return press_.held(); }

    void cancel(double time_s, bool covered, bool blur) override {
        const bool held = press_.held();
        const bool hovered = press_.cancel(covered).leave;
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
        window_->let_go();
        if (blur) window_->blur();
    }

    void forget() override {
        theme_.clear();   // first: the new window is given nothing of the old one's
        view_.clear();
        take_over(std::make_unique<PraxWindow>(1.0f, window_->on_gpu()));
    }

    bool draws_menus() const override { return window_->count("drop_menu") != 0; }

    engine::WindowOutput output() const override { return window_->output(); }

    bool wants_frame(double time_s) const override { return window_->wants_frame(time_s); }

private:
    // Does what the press's owner says (press_owner.h). Whether the window took the input.
    bool carry_out(engine::PressOwner::Route route, const core::interface::Input& e, double time_s, Events& events) {
        if (route.leave) window_->leave();
        if (route.to == Owner::Kit) window_->push(e);
        if (route.to != Owner::Page) return settle(time_s, events);
        if (route.leave) (void)settle(time_s, events);
        return pass(events);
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

    // From here on the window is drawn on the CPU, starting with this frame (window_host.cpp asks again, for pixels).
    bool lose_gpu(std::string why, std::string& error) {
        gpu_ = false;
        take_over(std::make_unique<PraxWindow>(1.0f, false));
        error = std::move(why);
        return false;
    }

    // Another window in this one's place, showing what this one was given.
    void take_over(std::unique_ptr<PraxWindow> window) {
        std::string error;
        if (!view_.empty() && window->read_tree(view_, error) && window->set_theme(theme_, error)) window->commit_tree();
        window_ = std::move(window);
        window_->set_page_host(pages_);
        window_->keys_go_to(keys_);
        press_ = {};
    }

    std::unique_ptr<PraxWindow> window_ = std::make_unique<PraxWindow>(1.0f);
    const PageHost* const pages_;
    std::string theme_, view_;   // what show was last given
    bool tried_gpu_ = false, gpu_ = false;
    Pixels pixels_;
    engine::PressOwner press_;
    engine::KeyHolder keys_ = engine::KeyHolder::Window;

    bool keeps_text_ = false;
};

}  // namespace

std::shared_ptr<engine::WindowPainter> make_prax_painter(const PageHost* pages) { return std::make_shared<PraxPainter>(pages); }

engine::WindowPainter* new_prax_painter() { return new PraxPainter(nullptr); }

}  // namespace nexus::app::window_prax
