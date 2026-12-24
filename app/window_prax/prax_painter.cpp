#include "prax_painter.h"

#include "json_lite.h"
#include "prax_window.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

namespace nexus::app::window_prax {

namespace {

namespace jl = nexus::starlark::detail;

// What the game's frame returned: the theme and the tree, as JSON, and the key of the node whose box is the band.
struct GameFrame {
    std::string theme;
    std::string view;
    std::string band;
};

bool read_frame(const std::string& json, GameFrame& out, std::string& error) {
    jl::JsonValue value;
    if (!jl::parse_json(json, value, error)) return false;
    const auto* object = value.as_object();
    if (object == nullptr) {
        error = "the game's frame is not an object";
        return false;
    }
    const auto theme = object->find("theme");
    const auto view = object->find("view");
    const auto band = object->find("band");
    if (theme == object->end() || view == object->end() || band == object->end() || band->second.as_string() == nullptr) {
        error = "the game's frame has no theme, view or band";
        return false;
    }
    out.theme = jl::json_dump(theme->second);
    out.view = jl::json_dump(view->second);
    out.band = *band->second.as_string();
    return true;
}

class PraxPainter final : public engine::WindowPainter {
public:
    bool paint(const engine::WindowPaint& f, std::string& error) override {
        painted_ = false;
        if (f.rgba == nullptr || f.width_px == 0 || f.height_px == 0 || !f.call_view || f.view_module.empty()) {
            error = "nothing to paint";
            return false;
        }
        const float scale = f.scale > 0.0f ? f.scale : 1.0f;
        if (!window_ || scale != scale_) {
            window_ = std::make_unique<PraxWindow>(scale);
            scale_ = scale;
        }
        if (!window_->ready()) {
            error = "Prax gave no window";
            return false;
        }
        call_view_ = f.call_view;
        view_module_ = f.view_module;
        state_ = f.state_json.empty() ? "{}" : f.state_json;
        GameFrame game;
        if (!frame_of(f, game, error)) return false;
        layer_ = last_layer_.empty() ? "{}" : last_layer_;
        if (!window_->set_theme(game.theme, error)) return false;
        width_ = static_cast<float>(f.width_px) / scale;
        const float height = static_cast<float>(f.height_px) / scale;
        if (!window_->frame(game.view, f.time_s, width_, height, error)) return false;
        const auto box = window_->box(game.band);
        if (!box) {
            error = "the game's band '" + game.band + "' was not laid out";
            return false;
        }
        // The band is the box of the game's node, wherever the game put it: only its pixels are copied over the frame.
        band_x0_ = std::clamp(box->x, 0.0f, width_);
        band_y0_ = std::clamp(box->y, 0.0f, height);
        band_x1_ = std::clamp(box->x + box->w, band_x0_, width_);
        band_y1_ = std::clamp(box->y + box->h, band_y0_, height);
        const auto px = [scale](float v, bool up) {
            return static_cast<std::uint32_t>(up ? std::ceil(v * scale) : std::floor(v * scale));
        };
        const std::uint32_t y0 = px(band_y0_, false), y1 = std::min(px(band_y1_, true), f.height_px);
        const std::uint32_t x0 = px(band_x0_, false), x1 = std::min(px(band_x1_, true), f.width_px);
        if (y1 <= y0 || x1 <= x0) return true;
        if (!window_->render(pixels_, error, y1)) return false;
        const std::uint32_t cols = std::min(x1, pixels_.width_px);
        for (std::uint32_t y = y0; y < std::min(y1, pixels_.height_px); ++y) {
            if (cols <= x0) break;
            std::memcpy(f.rgba + (static_cast<std::size_t>(y) * f.width_px + x0) * 4u,
                        pixels_.rgba.data() + (static_cast<std::size_t>(y) * pixels_.width_px + x0) * 4u,
                        static_cast<std::size_t>(cols - x0) * 4u);
        }
        painted_ = true;
        return true;
    }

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
        }
        return true;
    }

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

    bool cancel(double time_s) override {
        const bool held = owner_ == Owner::Painter;
        if (window_ && (held || hovering_)) {
            window_->pointer(held ? PraxWindow::Pointer::Cancel : PraxWindow::Pointer::Leave, -1.0f, -1.0f);
            std::string error;
            (void)window_->refresh(time_s, error);
        }
        // A press of the window's own is forgotten too: its release may go to what opened over the band, and the band
        // must take hovers again after that.
        owner_ = Owner::None;
        hovering_ = false;
        press_tab_.reset();
        return held;
    }

    bool pointer(const engine::WindowPointer& e, double time_s, engine::WindowPointerResult& result) override {
        result = {};
        using Kind = engine::WindowPointer::Kind;
        const bool inside = painted_ && e.x >= band_x0_ && e.y >= band_y0_ && e.x < band_x1_ && e.y < band_y1_;
        switch (e.kind) {
        case Kind::Down:
            if (!inside) {
                owner_ = Owner::Other;
                leave(time_s);
                if (window_) window_->blur();   // a press elsewhere takes the keyboard from the strip
                return false;
            }
            owner_ = Owner::Painter;
            press_tab_ = window_->tab_at(e.x, e.y);
            press_dragged_ = false;
            return take(PraxWindow::Pointer::Down, e, time_s, result);
        case Kind::Move:
            if (owner_ == Owner::Painter) {
                const auto under = window_->tab_at(e.x, e.y);
                if (!under || !press_tab_ || under->first != press_tab_->first) press_dragged_ = true;
                const bool taken = take(PraxWindow::Pointer::Move, e, time_s, result);
                if (result.moved_tab) press_dragged_ = true;
                return taken;
            }
            if (owner_ == Owner::Other) return false;
            if (inside) {
                hovering_ = true;
                return take(PraxWindow::Pointer::Move, e, time_s, result);
            }
            leave(time_s);
            return false;
        case Kind::Up:
            if (owner_ == Owner::Painter) {
                owner_ = Owner::None;
                const auto pressed = std::exchange(press_tab_, std::nullopt);
                const auto under = window_->tab_at(e.x, e.y);
                const bool taken = take(PraxWindow::Pointer::Up, e, time_s, result);
                // A click on the tab the tree selects chooses nothing in the kit; the engine still hears of it (the
                // hand-drawn strip opens the session menu there: window_shell.cpp click_native_tab).
                if (!result.chosen_tab && !result.moved_tab && !press_dragged_ && pressed && pressed->second && under &&
                    under->first == pressed->first) {
                    result.clicked_selected = pressed->first;
                }
                return taken;
            }
            owner_ = Owner::None;
            return false;
        case Kind::Cancel:
            if (owner_ == Owner::Painter) {
                owner_ = Owner::None;
                press_tab_.reset();
                return take(PraxWindow::Pointer::Cancel, e, time_s, result);
            }
            owner_ = Owner::None;
            return false;
        }
        return false;
    }

private:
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
    }

    static void with_error(const engine::WindowPaint& f, GameFrame& frame, const std::string& why,
                           const std::string& layer) {
        std::string shown;
        const std::string quoted = jl::json_escape(why);
        if (f.call_view(f.view_module, "with_error", "[" + frame.view + "," + quoted + "," + layer + "]", shown)) {
            frame.view = shown;
        }
    }

    bool take(PraxWindow::Pointer kind, const engine::WindowPointer& e, double time_s,
              engine::WindowPointerResult& result) {
        window_->pointer(kind, e.x, e.y);
        // The kit takes the event now, on the input, not on the next frame (v1: every visual change driven by input
        // happens on the input event).
        std::string error;
        if (window_->refresh(time_s, error)) {
            result.chosen_tab = window_->chosen_tab();
            result.moved_tab = window_->moved_tab();
            if (result.moved_tab) result.moved_strip = window_->moved_strip();
        }
        return true;
    }

    void leave(double time_s) {
        if (!hovering_ || !window_) return;
        hovering_ = false;
        window_->pointer(PraxWindow::Pointer::Leave, -1.0f, -1.0f);
        std::string error;
        (void)window_->refresh(time_s, error);
    }

    std::unique_ptr<PraxWindow> window_;
    engine::ViewCall call_view_;    // the last paint's: what a key at the strip's end asks the game
    std::string view_module_;
    std::string state_ = "{}";
    std::string layer_ = "{}";
    std::string last_layer_;    // the last layer the game's frame resolved
    GameFrame last_;            // the last frame the game returned
    float scale_ = 0.0f;
    float width_ = 0.0f;
    float band_x0_ = 0.0f, band_y0_ = 0.0f, band_x1_ = 0.0f, band_y1_ = 0.0f;  // the band's box, logical px
    std::optional<std::pair<std::string, bool>> press_tab_;  // the tab a held press began on, and whether selected
    bool press_dragged_ = false;                             // that press left its tab, or moved one
    bool painted_ = false;
    bool hovering_ = false;
    Owner owner_ = Owner::None;
    Pixels pixels_;
};

}  // namespace

std::shared_ptr<engine::WindowPainter> make_prax_painter() { return std::make_shared<PraxPainter>(); }

engine::WindowPainter* new_prax_painter() { return new PraxPainter(); }

}  // namespace nexus::app::window_prax
