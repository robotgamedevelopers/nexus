#include "stamp.h"

#include "picture_loads.h"

#include "pr/kit_box.h"
#include "pr/kit_icon.h"
#include "pr/kit_image.h"
#include "pr/layout_value.h"

#include <cstdlib>
#include <cstring>
#include <utility>

namespace nexus::app::window_prax {

namespace {

class Stamp final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        std::string session;
        std::optional<double> index;
        std::optional<float> size, radius, width;
        if (!r.text(node, "session", session, where) || !r.number(node, "index", 0, 1e6, index, where) ||
            !r.length(node, "size", size, where) || !r.length(node, "radius", radius, where) ||
            !r.length(node, "outline_width", width, where) || !r.color(node, "fill", next_.fill, where) ||
            !r.color(node, "outline_ink", next_.outline, where)) {
            return false;
        }
        if (!index || !size) return r.fail(where + " needs an index and a size");
        next_.session = std::strtoull(session.c_str(), nullptr, 10);
        next_.index = static_cast<std::size_t>(*index);
        next_.size = *size;
        next_.radius = radius.value_or(0.0f);
        next_.outline_width = width.value_or(0.0f);
        return true;
    }
    void commit() override {
        if (next_.session != spec_.session || next_.index != spec_.index) data_ = nullptr;   // another image: read its bytes
        spec_ = std::move(next_);
    }

    void declare(Frame& f, PrLayoutNode parent) override {
        loads_.poll();
        // The draft's vector keeps its bytes where they are, so their place says whether this is the same image.
        const std::uint8_t* data = nullptr;
        std::size_t size = 0;
        bool same = false;
        const bool have = f.facts().draft_image(spec_.session, spec_.index, [&](const std::uint8_t* d, std::size_t n) {
            data = d;
            size = n;
            // An image read from the synced state is a new copy each time: its bytes say that it is the same one.
            same = d == data_ && n == size_;
            if (!same && n != 0 && n == size_ && bytes_) same = std::memcmp(bytes_->data(), d, n) == 0;
            if (n != 0 && !same) bytes_ = std::make_shared<const std::string>(reinterpret_cast<const char*>(d), n);
        });
        if (!same) picture_.reset();
        data_ = data;
        size_ = size;
        if (have && size != 0 && !picture_ && f.images != nullptr && f.textures != nullptr) picture_ = loads_.want(bytes_, f.images, f.textures);

        PrKitBoxStyle box{};
        box.direction = PrKitDirection_Column;
        box.justify = PrKitJustify_Center;
        box.align = PrKitAlign_Center;
        box.overflow = PrKitOverflow_Clip;
        box.place.width = box.place.height = prKitPx(spec_.size);
        box.place.flex = PrKitFlex_Fixed;
        const PrLayoutNode node = prKitBox(f.kit, parent, PrKitBox{.key = ui_key(), .disabled = false}, box);
        const bool drawn = picture_ && picture_->done && picture_->source != nullptr;
        // A file that is no image has a page's glyph (v1: src/view.cpp attachmentStrip).
        const bool file = have && picture_ && picture_->done && !drawn;
        f.remember(given_key(), node, drawn ? "image" : !have ? "failed" : file ? "file" : "loading");
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& d) {
            for (auto& corner : d.radii) corner = prLayoutLengthPx(spec_.radius);
            if (drawn) return;
            if (spec_.fill) d.background = prColor16FromColor(*spec_.fill);
            if (!spec_.outline) return;
            d.outlineStyle = PrDrawBorderStyle_Solid;
            d.outlineColor = prColor16FromColor(*spec_.outline);
            d.outlineWidth = prLayoutUnitFromPx(spec_.outline_width);
            d.outlineOffset = -d.outlineWidth;
        });
        if (drawn) {
            PrKitImageStyle image{};
            image.fit = PrKitImageFit_Cover;
            image.place.width = image.place.height = prKitPx(spec_.size);
            image.place.flex = PrKitFlex_Fixed;
            (void)prKitImage(f.kit, node, PrKitImage{.key = 0, .image = picture_->source}, image);
            return;
        }
        PrKitIconStyle icon{};
        icon.size = spec_.size / 2;
        icon.tone = !have ? PrKitTone_Danger : file ? PrKitTone_Secondary : PrKitTone_Faint;
        (void)prKitIcon(f.kit, node, PrKitIcon{.key = 0, .icon = PrStudioIconKind(!have  ? PrStudioIconKind_Alert
                                                                                  : file ? PrStudioIconKind_Script
                                                                                         : PrStudioIconKind_More)}, icon);
    }

    bool wants_frame(double) const override { return loads_.loading(); }

private:
    struct Spec {
        std::uint64_t session = 0;
        std::size_t index = 0;
        float size = 0, radius = 0, outline_width = 0;
        std::optional<PrColor> fill, outline;
    };
    Spec spec_, next_;
    PictureLoads loads_;
    PictureLoads::Handle picture_;
    std::shared_ptr<const std::string> bytes_;
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

}  // namespace

std::unique_ptr<Element> make_stamp() { return std::make_unique<Stamp>(); }

}  // namespace nexus::app::window_prax
