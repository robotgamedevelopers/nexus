#include "prax_painter.h"

#include "prax_window.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>

namespace nexus::app::window_prax {

namespace {

constexpr char kModule[] = "scripts/views/window_tabs.star";
constexpr char kStrip[] = "ai_tabs";

std::string json_string(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                static const char* hex = "0123456789abcdef";
                out += "\\u00";
                out.push_back(hex[(c >> 4) & 0xf]);
                out.push_back(hex[c & 0xf]);
            } else {
                out.push_back(c);
            }
        }
    }
    return out + "\"";
}

class PraxPainter final : public engine::WindowPainter {
public:
    bool paint(const engine::WindowPaint& f, std::string& error) override {
        if (f.rgba == nullptr || f.width_px == 0 || f.band_px == 0 || !f.call_view) {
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
        // The theme, from the layer; a layer that does not resolve is refused by the game, and the last good layer is
        // drawn with in its place (never the defaults).
        std::string layer = f.layer_json.empty() ? "{}" : f.layer_json;
        std::string theme;
        if (!f.call_view(kModule, "kit_theme", "[" + layer + "]", theme)) {
            if (last_layer_.empty() || last_layer_ == layer) {
                error = theme;
                return false;
            }
            layer = last_layer_;
            if (!f.call_view(kModule, "kit_theme", "[" + layer + "]", theme)) {
                error = theme;
                return false;
            }
        }
        last_layer_ = layer;
        // The view; one that fails to run leaves the last good one, with the error, in the game's words.
        std::string view;
        if (f.call_view(kModule, "tab_view", "[" + f.state_json + "," + layer + "]", view)) {
            last_view_ = view;
            if (!f.script_error.empty()) {
                std::string shown;
                if (f.call_view(kModule, "with_error", "[" + view + "," + json_string(f.script_error) + "," + layer + "]",
                                shown)) {
                    view = shown;
                }
            }
        } else if (!last_view_.empty()) {
            const std::string why = view;
            std::string shown;
            view = f.call_view(kModule, "with_error", "[" + last_view_ + "," + json_string(why) + "," + layer + "]",
                               shown)
                ? shown
                : last_view_;
        } else {
            error = view;
            return false;
        }
        if (!window_->set_theme(theme, error)) return false;
        const float width = static_cast<float>(f.width_px) / scale;
        const std::uint32_t band = std::min(f.band_px, f.height_px);
        band_h_ = static_cast<float>(band) / scale;
        if (!window_->frame(view, f.time_s, width, band_h_, error)) return false;
        if (!window_->render(pixels_, error, band)) return false;
        const std::size_t row = static_cast<std::size_t>(std::min(pixels_.width_px, f.width_px)) * 4u;
        const std::uint32_t rows = std::min(pixels_.height_px, band);
        for (std::uint32_t y = 0; y < rows; ++y) {
            std::memcpy(f.rgba + static_cast<std::size_t>(y) * f.width_px * 4u,
                        pixels_.rgba.data() + static_cast<std::size_t>(y) * pixels_.width_px * 4u, row);
        }
        return true;
    }

    bool pointer(const engine::WindowPointer& e, double time_s, std::optional<std::string>& chosen) override {
        chosen.reset();
        if (!window_ || !window_->ready() || band_h_ <= 0.0f) return false;
        const bool inside = e.x >= 0.0f && e.y >= 0.0f && e.y < band_h_;
        // A press taken in the band is held to its release, wherever the pointer goes.
        if (!inside && !(pressed_ && (e.kind == engine::WindowPointer::Kind::Move ||
                                      e.kind == engine::WindowPointer::Kind::Up ||
                                      e.kind == engine::WindowPointer::Kind::Cancel))) {
            return false;
        }
        switch (e.kind) {
        case engine::WindowPointer::Kind::Move: window_->pointer(PraxWindow::Pointer::Move, e.x, e.y); break;
        case engine::WindowPointer::Kind::Down:
            pressed_ = true;
            window_->pointer(PraxWindow::Pointer::Down, e.x, e.y);
            break;
        case engine::WindowPointer::Kind::Up:
            pressed_ = false;
            window_->pointer(PraxWindow::Pointer::Up, e.x, e.y);
            break;
        case engine::WindowPointer::Kind::Cancel:
            pressed_ = false;
            window_->pointer(PraxWindow::Pointer::Cancel, e.x, e.y);
            break;
        }
        // The kit takes the event now, on the input, not on the next frame (v1: every visual change driven by input
        // happens on the input event).
        std::string error;
        if (window_->refresh(time_s, error)) chosen = window_->chosen_tab(kStrip);
        return true;
    }

private:
    std::unique_ptr<PraxWindow> window_;
    std::string last_layer_;    // the last layer the game's theme resolved
    std::string last_view_;     // the last tree the game's view returned
    float scale_ = 0.0f;
    float band_h_ = 0.0f;
    bool pressed_ = false;
    Pixels pixels_;
};

}  // namespace

std::shared_ptr<engine::WindowPainter> make_prax_painter() { return std::make_shared<PraxPainter>(); }

}  // namespace nexus::app::window_prax
