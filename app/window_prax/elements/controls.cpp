#include "controls.h"

#include "kit_names.h"
#include "place.h"

#include "pr/image_texture_source.h"

#include <utility>

namespace nexus::app::window_prax {

namespace {

class Spacer final : public Element {
public:
    bool read(Reader&, const JsonValue&, const std::string&) override { return true; }
    void commit() override {}
    void declare(Frame& f, PrLayoutNode parent) override {
        f.remember(given_key(), prKitSpacer(f.kit, parent, PrKitSpacer{.key = ui_key()}));
    }
};

class Button final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        return r.text(node, "text", next_.text, where) &&
               r.choice(node, "variant", kButtonVariants, next_.variant, where) &&
               r.choice(node, "size", kSizes, next_.size, where) && r.flag(node, "selected", next_.selected, where) &&
               r.flag(node, "disabled", next_.disabled, where) && next_.place.read(r, node, where);
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        PrKitButtonStyle style{};
        if (spec_.variant) style.variant = *spec_.variant;
        if (spec_.size) style.size = *spec_.size;
        PrKitButton button{};
        button.key = ui_key();
        button.text = view_of(spec_.text);
        button.selected = spec_.selected.value_or(false);
        button.disabled = spec_.disabled.value_or(false);
        const PrLayoutNode node = node_ = prKitButton(f.kit, parent, button, style);
        if (spec_.place.any) prKitPlace(f.kit, node, spec_.place.kit);
        f.remember(given_key(), node, spec_.text);
        if (prKitActivated(f.kit, node)) f.emit("{\"kind\":\"pressed\",\"key\":" + jl::json_escape(given_key()) + "}");
    }

    // Enter and Space press it, with no modifier (Prax's own rule, ui.cpp routeKey); every other key goes on, whatever
    // was clicked last, as v1.0.80's goes to the prompt.
    bool keyboard(const Frame& f, const PrAppEvent& e) const override {
        if (!f.has_keyboard(node_)) return false;
        constexpr PrAppModifierFlags kHeld = PrAppModifierFlag_Shift | PrAppModifierFlag_Control | PrAppModifierFlag_Alt |
                                             PrAppModifierFlag_Super;
        return (e.modifiers & kHeld) == 0 && (e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp) &&
               (e.keyboard.key == PrAppKey_Enter || e.keyboard.key == ' ');
    }
    bool keeps_text() const override { return true; }

private:
    struct Spec {
        std::string text;
        std::optional<PrKitButtonVariant> variant;
        std::optional<PrKitControlSize> size;
        std::optional<bool> selected, disabled;
        PlaceSpec place;
    };
    Spec spec_, next_;
    PrLayoutNode node_ = kPrLayoutNodeNone;
};

class Image final : public Element {
public:
    ~Image() override { prTextureSourceRelease(source_); }

    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        return r.text(node, "blob", next_.blob, where) && r.choice(node, "fit", kImageFits, next_.fit, where) &&
               next_.place.read(r, node, where);
    }

    void commit() override {
        if (next_.blob != spec_.blob) {
            prTextureSourceRelease(source_);
            source_ = nullptr;
            opened_ = false;
        }
        spec_ = std::move(next_);
    }

    void declare(Frame& f, PrLayoutNode parent) override {
        if (!opened_ && !spec_.blob.empty() && f.images != nullptr) {
            opened_ = f.facts().blob(spec_.blob, [&](const std::uint8_t* data, std::size_t size) {
                if (prImageTextureSourceOpenBytes(PrByteView{data, size}, f.images, nullptr, PrImageTextureColor_Srgb,
                                                  &source_) != PrStatus_Ok) {
                    prTextureSourceRelease(source_);
                    source_ = nullptr;
                }
            });
            if (opened_ && source_ == nullptr) {
                f.emit("{\"kind\":\"image_failed\",\"key\":" + jl::json_escape(given_key()) + ",\"blob\":" +
                       jl::json_escape(spec_.blob) + "}");
            }
        }
        PrLayoutNode node = kPrLayoutNodeNone;
        if (source_ != nullptr) {
            PrKitImageStyle style{};
            style.fit = spec_.fit.value_or(PrKitImageFit_Contain);
            style.place = spec_.place.kit;
            node = prKitImage(f.kit, parent, PrKitImage{.key = ui_key(), .image = source_}, style);
        } else {
            PrKitBoxStyle style{};
            style.place = spec_.place.kit;
            node = prKitBox(f.kit, parent, PrKitBox{.key = ui_key(), .disabled = false}, style);
        }
        f.remember(given_key(), node);
    }

private:
    struct Spec {
        std::string blob;
        std::optional<PrKitImageFit> fit;
        PlaceSpec place;
    };
    Spec spec_, next_;
    const PrTextureSource* source_ = nullptr;
    bool opened_ = false;   // the blob's bytes came, and were an image or not
};

}  // namespace

std::unique_ptr<Element> make_spacer() { return std::make_unique<Spacer>(); }
std::unique_ptr<Element> make_button() { return std::make_unique<Button>(); }
std::unique_ptr<Element> make_image() { return std::make_unique<Image>(); }

}  // namespace nexus::app::window_prax
