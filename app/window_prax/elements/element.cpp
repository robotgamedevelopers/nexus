#include "element.h"

#include "pr/color_space.h"
#include "pr/layout_query.h"
#include "pr/layout_value.h"

#include <algorithm>
#include <cstdlib>
#include <cstdio>

namespace nexus::app::window_prax {

namespace {

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "oklch(0.86 0.1 235)": three numbers between spaces, L 0 to 1, C 0 to 1, H in degrees; what sRGB cannot show is
// clamped channel by channel, as v1 shows it (src/view.cpp cursorFill).
std::optional<PrColor> parse_oklch(std::string_view text) {
    const std::string numbers(text.substr(6, text.size() - 7));
    double lch[3] = {};
    const char* at = numbers.c_str();
    for (double& value : lch) {
        char* next = nullptr;
        value = std::strtod(at, &next);
        if (next == at || !std::isfinite(value)) return std::nullopt;
        at = next;
    }
    while (*at == ' ') ++at;
    if (at != numbers.c_str() + numbers.size() || lch[0] < 0 || lch[0] > 1 || lch[1] < 0 || lch[1] > 1 || std::abs(lch[2]) > 360) return std::nullopt;
    double rgb[3] = {};
    prColorConvert(PrColorSpace_Oklch, PrColorSpace_Srgb, lch, rgb);
    const auto channel = [](double v) { return static_cast<float>(std::clamp(v, 0.0, 1.0)); };
    return PrColor{channel(rgb[0]), channel(rgb[1]), channel(rgb[2]), 1.0f};
}

}  // namespace

std::optional<PrColor> parse_color(std::string_view hex) {
    if (hex.size() > 7 && hex.substr(0, 6) == "oklch(" && hex.back() == ')') return parse_oklch(hex);
    if ((hex.size() != 7 && hex.size() != 9) || hex[0] != '#') return std::nullopt;
    std::uint32_t value = 0;
    for (std::size_t i = 1; i < hex.size(); ++i) {
        const int d = hex_digit(hex[i]);
        if (d < 0) return std::nullopt;
        value = (value << 4) | static_cast<std::uint32_t>(d);
    }
    return hex.size() == 7 ? prColorFromHex(value) : prColorFromHexAlpha(value);
}

// ---- Reader ---------------------------------------------------------------------------------------------------------

const JsonValue* Reader::field(const JsonValue& node, const char* name) {
    const auto* object = node.as_object();
    if (object == nullptr) return nullptr;
    const auto found = object->find(name);
    return found == object->end() ? nullptr : &found->second;
}

bool Reader::number(const JsonValue& node, const char* name, double lo, double hi, std::optional<double>& out,
                    const std::string& where) {
    const auto* value = field(node, name);
    if (value == nullptr) return true;
    double v = 0;
    if (const auto* d = std::get_if<double>(&value->data)) {
        v = *d;
    } else if (const auto* i = std::get_if<std::int64_t>(&value->data)) {
        v = static_cast<double>(*i);
    } else {
        return fail(where + "." + name + " is not a number");
    }
    if (!std::isfinite(v) || v < lo || v > hi) {
        return fail(where + "." + name + " is out of its range [" + std::to_string(lo) + ", " + std::to_string(hi) +
                    "]");
    }
    out = v;
    return true;
}

bool Reader::number(const JsonValue& node, const char* name, double lo, double hi, std::optional<float>& out,
                    const std::string& where) {
    std::optional<double> v;
    if (!number(node, name, lo, hi, v, where)) return false;
    if (v) out = static_cast<float>(*v);
    return true;
}

bool Reader::length(const JsonValue& node, const char* name, std::optional<float>& out, const std::string& where,
                    double lo) {
    return number(node, name, lo, kMaxLength, out, where);
}

bool Reader::flag(const JsonValue& node, const char* name, std::optional<bool>& out, const std::string& where) {
    const auto* value = field(node, name);
    if (value == nullptr) return true;
    const auto* b = std::get_if<bool>(&value->data);
    if (b == nullptr) return fail(where + "." + name + " is not true or false");
    out = *b;
    return true;
}

bool Reader::color(const JsonValue& node, const char* name, std::optional<PrColor>& out, const std::string& where) {
    const auto* value = field(node, name);
    if (value == nullptr) return true;
    const auto* s = value->as_string();
    const auto parsed = s != nullptr ? parse_color(*s) : std::nullopt;
    if (!parsed) return fail(where + "." + name + " is not a #rrggbb, #rrggbbaa or oklch(L C H) colour");
    out = parsed;
    return true;
}

bool Reader::text(const JsonValue& node, const char* name, std::string& out, const std::string& where) {
    const auto* value = field(node, name);
    if (value == nullptr) return true;
    const auto* s = value->as_string();
    if (s == nullptr) return fail(where + "." + name + " is not text");
    out = *s;
    return true;
}

Element* Reader::child(const JsonValue& node, const std::string& where) {
    if (node.as_object() == nullptr) {
        fail(where + " is not an object");
        return nullptr;
    }
    std::string kind, key;
    if (!text(node, "kind", kind, where) || !text(node, "key", key, where)) return nullptr;
    // A path of places, with a little of each key for the reader of an error: never the whole key, which every node under
    // this one would carry again.
    std::string name = key.empty() ? kind : key;
    if (name.size() > 32) {
        std::size_t end = 32;
        while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) --end;   // never half a character
        name.resize(end);
    }
    const std::string at = where + "(" + name + ")";
    std::string why;
    Element* element = tree_.obtain(kind, key.empty() ? "@" + where : key, key, why);
    if (element == nullptr) {
        fail(at + why);
        return nullptr;
    }
    if (!element->read(*this, node, at)) {
        fail(at + " was refused");
        return nullptr;
    }
    return element;
}

bool Reader::children(const JsonValue& node, std::vector<Element*>& out, const std::string& where) {
    out.clear();
    const auto* list = field(node, "children");
    if (list == nullptr) return true;
    const auto* items = list->as_array();
    if (items == nullptr) return fail(where + ".children is not a list");
    out.reserve(items->size());
    for (std::size_t i = 0; i < items->size(); ++i) {
        Element* element = child((*items)[i], where + ".children[" + std::to_string(i) + "]");
        if (element == nullptr) return false;
        out.push_back(element);
    }
    return true;
}

// ---- Frame ----------------------------------------------------------------------------------------------------------

Frame::~Frame() { prTextLayoutDestroy(measure_); }

void Frame::emit(std::string event_json) {
    if (std::find(events_.begin(), events_.end(), event_json) == events_.end()) events_.push_back(std::move(event_json));
}

void Frame::declare(Element& child, PrLayoutNode parent) { child.declare(*this, parent); }

void Frame::remember(const std::string& key, PrLayoutNode node, std::string shown) {
    if (!key.empty()) keyed_.push_back(Keyed{key, node, std::move(shown)});
}

PrLayoutNode Frame::find(const std::string& key) const {
    for (const auto& k : keyed_) {
        if (k.key == key) return k.node;
    }
    return kPrLayoutNodeNone;
}

void Frame::set_ink(PrLayoutNode node, PrColor ink) {
    restyle_color(node, [&](PrLayoutColorStyle& colors) { colors.color = prColor16FromColor(ink); });
}

float Frame::sides(PrLayoutNode node) {
    const auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
    const auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
    const auto inset = [&](PrRectSide side) {
        return prLayoutUnitToPx(prLayoutWordPxValue(box.padding[side].bits)) + prLayoutUnitToPx(box.border[side]);
    };
    return inset(PrRectSide_Left) + inset(PrRectSide_Right);
}

float Frame::advance(std::string_view text, PrTextFont* font) {
    if (font == nullptr || shaper == nullptr) return 0.0f;
    if (measure_ == nullptr) measure_ = prTextLayoutCreate();
    ++advances_;
    PrTextLayoutDesc desc{};
    desc.text = view_of(text);
    desc.font = font;
    desc.shaper = shaper;
    prTextLayoutSet(measure_, &desc);
    return std::ceil(prTextLayoutExtent(measure_).x);
}

PrLayoutNode Frame::topmost(PrVec2 point) const {
    // As Prax routes the pointer: a node it was told to look through (its own overlay, which every layer is in, or all
    // that is under such a node) is not it.
    std::vector<PrLayoutNode> hits(32);
    const PrLayoutVec at = prLayoutVecFromPx(point);
    const std::uint32_t found = prLayoutTreeHitTest(tree, at, hits.data(), static_cast<std::uint32_t>(hits.size()));
    if (found > hits.size()) {
        hits.resize(found);
        (void)prLayoutTreeHitTest(tree, at, hits.data(), found);
    }
    hits.resize(found);
    for (const PrLayoutNode hit : hits) {
        if ((prUiFlags(ui, hit) & PrUiFlag_Transparent) != 0) continue;
        bool through = false;
        for (PrLayoutNode n = hit; n != kPrLayoutNodeNone; n = prLayoutNodeParent(tree, n)) {
            through = through || (prUiFlags(ui, n) & PrUiFlag_SubtreeTransparent) != 0;
        }
        if (!through) return hit;
    }
    return kPrLayoutNodeNone;
}

bool Frame::inside(PrLayoutNode node, PrLayoutNode ancestor) const {
    if (ancestor == kPrLayoutNodeNone) return false;
    for (; node != kPrLayoutNodeNone; node = prLayoutNodeParent(tree, node)) {
        if (node == ancestor) return true;
    }
    return false;
}

PrRect Frame::bounds(PrLayoutNode node) const {
    return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
}

// ---- ElementTree ----------------------------------------------------------------------------------------------------

Element* ElementTree::obtain(const std::string& kind, const std::string& key, const std::string& given,
                             std::string& why) {
    const auto make = find_element_kind(kind);
    if (make == nullptr) {
        why = " is of a kind the engine does not draw: '" + kind + "'";
        return nullptr;
    }
    const Id id{kind, key};
    if (!seen_.emplace(id, true).second) {
        why = ": two nodes of the kind " + kind + " have the key '" + key + "'";
        return nullptr;
    }
    Element* element = nullptr;
    if (const auto held = held_.find(id); held != held_.end()) {
        element = held->second.get();
    } else {
        auto fresh = make();
        fresh->key_ = key;
        fresh->given_key_ = given;
        fresh->ui_key_ = given.empty() ? PrUiKey{0} : prHashString(view_of(given), prHashString(view_of(kind), 0));
        element = fresh.get();
        made_[id] = std::move(fresh);
    }
    next_.push_back(element);
    return element;
}

bool ElementTree::read(std::string_view view_json, std::string& error) {
    discard();
    JsonValue json;
    if (!jl::parse_json(view_json, json, error)) return false;
    Reader reader(*this);
    const Element* root = reader.child(json, "tree");
    if (root != nullptr && seen_.count(Id{"panel", root->key()}) == 0) reader.fail("the tree's root is a panel");
    if (root == nullptr || !reader.error.empty()) {
        error = reader.error;
        discard();
        return false;
    }
    ready_ = true;
    return true;
}

void ElementTree::commit() {
    if (!ready_) return;
    for (auto& [id, element] : made_) held_[id] = std::move(element);
    made_.clear();
    live_ = std::move(next_);
    next_.clear();
    for (auto it = held_.begin(); it != held_.end();) {
        if (seen_.count(it->first) != 0) {
            ++it;
            continue;
        }
        left_.push_back(std::move(it->second));
        it = held_.erase(it);
    }
    seen_.clear();
    ready_ = false;
    for (Element* element : live_) element->commit();
}

void ElementTree::discard() {
    next_.clear();
    seen_.clear();
    made_.clear();
    ready_ = false;
}

std::size_t ElementTree::count(std::string_view kind) const {
    return static_cast<std::size_t>(
        std::count_if(held_.begin(), held_.end(), [&](const auto& item) { return item.first.first == kind; }));
}

}  // namespace nexus::app::window_prax
