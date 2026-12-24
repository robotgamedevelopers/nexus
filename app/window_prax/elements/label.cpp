#include "label.h"

#include "kit_names.h"

#include <utility>

namespace nexus::app::window_prax {

bool LabelSpec::read(Reader& r, const JsonValue& node, const std::string& where) {
    *this = {};
    return r.text(node, "text", text, where) && r.choice(node, "role", kRoles, role, where) &&
           r.choice(node, "tone", kTones, tone, where) && r.choice(node, "wrap", kWraps, wrap, where) &&
           r.choice(node, "align", kTextAligns, align, where) && r.flag(node, "preserve", preserve, where) &&
           r.color(node, "ink", ink, where) && place.read(r, node, where);
}

PrLayoutNode LabelSpec::declare(Frame& f, PrLayoutNode parent, const std::string& key) const {
    PrKitTextStyle style{};
    if (role) style.role = *role;
    if (tone) style.tone = *tone;
    if (wrap) style.wrap = *wrap;
    if (align) style.align = *align;
    if (preserve) style.preserve = *preserve;
    const PrLayoutNode node = prKitLabel(
        f.kit, parent, PrKitLabel{.key = key.empty() ? PrUiKey{0} : key_of(key), .text = view_of(text)}, style);
    if (ink) f.set_ink(node, *ink);
    if (place.any) prKitPlace(f.kit, node, place.kit);
    f.remember(key, node, text);
    return node;
}

namespace {

class Label final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override { return next_.read(r, node, where); }
    void commit() override { spec_ = std::move(next_); }
    void declare(Frame& f, PrLayoutNode parent) override { (void)spec_.declare(f, parent, given_key()); }

private:
    LabelSpec spec_, next_;
};

}  // namespace

std::unique_ptr<Element> make_label() { return std::make_unique<Label>(); }

}  // namespace nexus::app::window_prax
