#include "legacy.h"

#include "kit_names.h"
#include "place.h"

#include <algorithm>
#include <utility>

namespace nexus::app::window_prax {

namespace {

// A rectangle of the picture, in its pixels.
struct Part {
    std::uint32_t x = 0, y = 0, w = 0, h = 0;
    bool operator==(const Part& o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
};

class Legacy final : public Element {
public:
    ~Legacy() override { prTextureSourceRelease(source_); }

    bool read(Reader& r, const JsonValue& node, const std::string& where) override { return next_.read(r, node, where); }
    void commit() override { spec_ = next_; }

    void declare(Frame& f, PrLayoutNode parent) override {
        if (serial_ != f.serial && f.legacy.rgba != nullptr) {
            serial_ = f.serial;   // a new frame's picture
            take(f);
        }
        PrKitBoxStyle box{};
        box.overflow = PrKitOverflow_Clip;
        box.place = spec_.kit;
        node_ = prKitStack(f.kit, parent, PrKitBox{.key = ui_key(), .disabled = false}, box);
        f.remember(given_key().empty() ? std::string("legacy") : given_key(), node_);
        f.legacy_nodes.push_back(node_);
        if (source_ == nullptr) return;
        // Over the box and out of its flow, so that the picture's own size decides nothing.
        const PrLayoutNode layer = prKitLayer(f.kit, node_, PrKitBox{}, PrKitBoxStyle{});
        PrKitImageStyle style{};
        style.fit = PrKitImageFit_Fill;
        style.place.width = prKitPx(static_cast<float>(part_.w) / f.scale);
        style.place.height = prKitPx(static_cast<float>(part_.h) / f.scale);
        style.place.flex = PrKitFlex_Fixed;
        style.place.align = PrKitAlign_Start;
        (void)prKitImage(f.kit, layer, PrKitImage{.key = 0, .image = source_}, style);
    }

    void laid_out(Frame& f) override {
        const PrRect r = f.bounds(node_);
        const auto px = [&](float v) { return static_cast<std::uint32_t>(std::lround(std::max(0.0f, v) * f.scale)); };
        Part now;
        now.x = px(r.left);
        now.y = px(r.top);
        now.w = px(r.right) - std::min(now.x, px(r.right));
        now.h = px(r.bottom) - std::min(now.y, px(r.bottom));
        if (now == want_) return;
        want_ = now;
        if (f.legacy.rgba == nullptr) return;   // an input's rounds: the next frame brings a picture
        take(f);
        f.again();
    }

private:
    void take(Frame& f) {
        prTextureSourceRelease(source_);
        source_ = nullptr;
        const auto& picture = f.legacy;
        part_ = want_;
        part_.x = std::min(part_.x, picture.width_px);
        part_.y = std::min(part_.y, picture.height_px);
        part_.w = std::min(part_.w, picture.width_px - part_.x);
        part_.h = std::min(part_.h, picture.height_px - part_.y);
        if (part_.w == 0 || part_.h == 0) return;
        const std::size_t stride = static_cast<std::size_t>(picture.width_px) * 4u;
        const PrPixelView pixels{picture.rgba + part_.y * stride + part_.x * std::size_t{4}, stride,
                                 PrUVec2{part_.w, part_.h}};
        source_ = prTextureSourceCreateCopy(pixels, PrPixelFormat_Rgba8, PrTextureAlpha_None);
    }

    PlaceSpec spec_, next_;
    PrLayoutNode node_ = kPrLayoutNodeNone;
    Part want_, part_;                        // the box as last laid out, and what `source_` holds
    const PrTextureSource* source_ = nullptr;
    std::uint64_t serial_ = 0;
};

}  // namespace

std::unique_ptr<Element> make_legacy() { return std::make_unique<Legacy>(); }

}  // namespace nexus::app::window_prax
