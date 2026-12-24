#include "scanner.h"

#include "app/window/scanner_strip.h"
#include "kit_names.h"
#include "label.h"
#include "place.h"

#include "pr/color_space.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <set>
#include <utility>

namespace nexus::app::window_prax {

namespace {

namespace w = nexus::app::window;
using Look = nexus::app::sync::CursorLook;

constexpr std::pair<std::string_view, Look> kLooks[] = {
    {"none", Look::None}, {"grey", Look::Grey}, {"pulse", Look::Pulse}, {"red", Look::Red}, {"outline", Look::Outline},
};
constexpr std::pair<std::string_view, w::Motion> kMotions[] = {{"ease", w::Motion::Ease}, {"linear", w::Motion::Linear}};

// More agents than this are not told apart: the badge's number is what grows.
constexpr double kMostAgents = 1e6;

struct Session {
    std::uint64_t key = 0;
    Look look = Look::None;
    unsigned agents = 1;

    bool read(Reader& r, const JsonValue& node, const std::string& where) {
        std::string id;
        std::optional<Look> shown;
        std::optional<double> count;
        if (!r.text(node, "session", id, where) || !r.choice(node, "look", kLooks, shown, where) ||
            !r.number(node, "agents", 0, kMostAgents, count, where)) {
            return false;
        }
        if (id.empty()) return r.fail(where + " has no session");
        // The game names a session by its id, or by any other name of its own for a page with none.
        // By its id the strip is the one the prompt's caret takes its time from (ScannerStrips::session_key).
        std::uint64_t number = 0;
        const auto [end, bad] = std::from_chars(id.data(), id.data() + id.size(), number);
        key = bad == std::errc{} && end == id.data() + id.size() ? w::ScannerStrips::session_key(number)
                                                                  : prHashString(view_of(id), 0x5363616eu);
        look = shown.value_or(Look::None);
        agents = static_cast<unsigned>(count.value_or(1));
        return true;
    }
};

struct Badge {
    std::string prefix;
    LabelSpec label;
    std::optional<PrColor> fill;
    std::optional<float> radius, padding_x, padding_y;
};

struct Spec {
    Session session;
    std::vector<Session> others;
    double nudges = 0;
    bool still = false;
    double battery_idle_seconds = 0;
    w::ScannerStyle style;
    std::optional<float> room, cell_width, cell_height, radius, gap, outline_width;
    std::optional<PrColor> off, on;
    PrColor broken{};
    double core = 0, dim = 0, peak = 1;
    double glow_radius = 0, glow_strength = 0, rest_glow_radius = 0, rest_glow_strength = 0;
    std::optional<Badge> badge;
    PlaceSpec place;
};

// The lamp of a light: its rim and glow (`body`), and its middle, where the filament burns toward white (`core`). Its
// brightness goes with the square of its light and its white with the cube, so a lamp the head leaves cools as a bulb
// does: its white core goes first, then its colour dies away into the dark housing (v1: src/view.cpp scannerLamp).
struct Lamp {
    PrColor body, core;
};
Lamp lamp_of(const Spec& s, std::uint8_t level, std::uint16_t peak, std::uint8_t lit) {
    const PrColor off = *s.off, on = *s.on;
    const double light = level / 255.0;
    const double gain = std::lerp(s.dim, peak / 64.0, light * light);
    const double hot = std::clamp(s.core, 0.0, 1.0) * light * light * light;
    const auto channel = [&](float a, float b, double white) {
        if (lit == 0) return a;
        const auto idle = prColorTransferDecodeDouble(PrColorTransfer_Srgb, a);
        const auto full = std::lerp(prColorTransferDecodeDouble(PrColorTransfer_Srgb, b), 1.0, white) * gain;
        return static_cast<float>(prColorTransferEncodeDouble(PrColorTransfer_Srgb, std::lerp(idle, full, lit / 255.0)));
    };
    return {{channel(off.r, on.r, 0), channel(off.g, on.g, 0), channel(off.b, on.b, 0), 1},
            {channel(off.r, on.r, hot), channel(off.g, on.g, hot), channel(off.b, on.b, hot), 1}};
}

PrColor faded(PrColor c, float alpha) {
    c.a = alpha;
    return c;
}

// A soft glow round a cell, in its own colour: a tight halo and a wider bloom, `strength` (0 to 1) of the light reaching
// out about `reach` px. It is painted outside the cell and takes no room. The strength is quantized to 1/64, so the
// paint records stay bounded (v1: src/view.cpp glowShadows).
std::uint32_t glow_shadows(PrLayoutShadow* out, PrColor color, double strength, float reach) {
    const double alpha = std::round(std::clamp(strength, 0.0, 1.0) * 64) / 64;
    if (alpha <= 0 || reach <= 0) return 0;
    out[0] = out[1] = PrLayoutShadow{};
    out[0].blur = reach * 0.45f;
    out[0].color = prColor16FromColor(faded(color, static_cast<float>(alpha * 0.7)));
    out[1].blur = reach * 1.1f;
    out[1].color = prColor16FromColor(faded(color, static_cast<float>(alpha * 0.55)));
    return 2;
}

class Scanner final : public ScannerBar {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        auto& s = next_;
        auto& y = s.style;
        std::optional<bool> still;
        std::optional<double> nudges, share, person, battery_idle;
        std::optional<w::Motion> motion;
        // The ranges are v1's (src/window_app.cpp, transcript_style and ui_style).
        const auto between = [&](const char* name, double least, double most, double& out) {
            std::optional<double> v;
            if (!r.number(node, name, least, most, v, where)) return false;
            if (v) out = *v;
            return true;
        };
        const auto plain = [&](const char* name, double most, double& out) {
            std::optional<double> v;
            if (!r.number(node, name, 0, most, v, where)) return false;
            if (v) out = *v;
            return true;
        };
        if (!s.session.read(r, node, where) || !r.flag(node, "still", still, where) ||
            !r.number(node, "nudges", 0, 1e15, nudges, where) || !r.length(node, "room", s.room, where) ||
            !r.length(node, "cell_width", s.cell_width, where) || !r.length(node, "cell_height", s.cell_height, where) ||
            !r.length(node, "radius", s.radius, where) || !r.length(node, "gap", s.gap, where) ||
            !r.length(node, "outline_width", s.outline_width, where) || !r.color(node, "off", s.off, where) ||
            !r.color(node, "on", s.on, where) || !plain("core", 1, s.core) || !plain("dim", 1, s.dim) ||
            !between("peak", 1, 8, s.peak) || !plain("glow_radius", 64, s.glow_radius) ||
            !plain("glow_strength", 1, s.glow_strength) || !plain("rest_glow_radius", 64, s.rest_glow_radius) ||
            !plain("rest_glow_strength", 1, s.rest_glow_strength) || !between("seconds", 0.4, 10, y.seconds) ||
            !between("spread", 0.01, 4096, y.spread) || !between("ease", 0.005, 2, y.ease) ||
            !between("fade", 0.005, 3, y.fade) || !plain("decay", 3, y.decay) || !plain("count_hold", 3, y.count_hold) ||
            !plain("pause", 3, y.pause) ||
            !plain("pulse_floor", 1, y.pulse_floor) || !plain("nudge_peak", 1, y.nudge_peak) ||
            !between("nudge_seconds", 0.05, 2, y.nudge_seconds) || !plain("nudge_dark_seconds", 2, y.nudge_dark_seconds) ||
            !r.number(node, "battery_idle_seconds", 0, 3600, battery_idle, where) ||
            !r.number(node, "share_percent", 1, 100, share, where) ||
            !r.number(node, "person_max_percent", 1, 100, person, where) ||
            !r.choice(node, "motion", kMotions, motion, where) || !read_curve(r, node, where) ||
            !read_broken(r, node, where) || !read_badge(r, node, where) || !read_others(r, node, where) ||
            !s.place.read(r, node, where)) {
            return false;
        }
        if (!s.room || !s.cell_width || !s.cell_height || !s.gap || !s.off || !s.on) {
            return r.fail(where + " needs room, cell_width, cell_height, gap, off and on");
        }
        s.still = still.value_or(false);
        s.battery_idle_seconds = battery_idle.value_or(0);
        s.nudges = nudges.value_or(0);
        if (share) y.share_percent = static_cast<float>(*share);
        if (person) y.person_max_percent = static_cast<float>(*person);
        if (motion) y.motion = *motion;
        return true;
    }

    void commit() override {
        // A nudge is the count gone up, for the session that shows; the first tree's count is where it starts.
        if (committed_ && next_.session.key == spec_.session.key && next_.nudges > spec_.nudges) nudged_ = true;
        committed_ = true;
        spec_ = std::move(next_);
    }

    Shown take(Frame& f) override {
        const auto& s = spec_;
        auto& strips = f.scanner_strips;
        const bool still = is_still(f);
        if (nudged_ && nudged_at_ != f.serial) {
            // Once, on the first round after it came.
            strips.nudge(s.session.key, f.time_s);
            nudged_at_ = f.serial;
            nudged_ = false;
        }
        std::set<std::uint64_t> live{s.session.key};
        bool waiting = false;
        for (const auto& other : s.others) {
            if (!live.insert(other.key).second) continue;
            waiting |= strips.follow(other.key, other.look, other.agents, f.time_s, s.style);
        }
        strips.keep(live);
        w::ScannerRoom room{*s.room, *s.cell_width, *s.gap, [&](unsigned over) { return badge_width(f, over); }};
        frame_ = strips.show(s.session.key, s.session.look, s.session.agents, f.time_s, still, s.style, room);
        animating_ = frame_->animating || waiting;
        return {frame_->look, frame_->above};
    }

    PrLayoutNode row() const override { return row_; }

    double clock(const Frame& f) const override {
        return f.scanner_strips.clock(spec_.session.key, f.time_s);
    }

    void declare(Frame& f, PrLayoutNode parent) override {
        const auto& s = spec_;
        if (!frame_) (void)take(f);
        const w::ScannerFrame frame = *std::exchange(frame_, std::nullopt);
        row_ = kPrLayoutNodeNone;
        if (frame.look == Look::None) return;

        PrKitBoxStyle style{};
        style.direction = PrKitDirection_Row;
        style.align = PrKitAlign_Center;
        style.place = s.place.kit;
        const PrLayoutNode row = prKitBox(f.kit, parent, PrKitBox{.key = ui_key(), .disabled = false}, style);
        row_ = row;
        f.remember(given_key(), row);
        // The lamps' glow reaches past their boxes: the row is a stacking context of its own, so a lamp's level orders it
        // among its neighbours alone.
        stack(f, row, 0);
        if (frame.look == Look::Red) {
            const PrLayoutNode node = cell(f, row, 0, s.broken);
            glow(f, node, s.broken, s.rest_glow_strength, static_cast<float>(s.rest_glow_radius), nullptr, -1);
            return;
        }
        if (frame.look == Look::Outline) {
            declare_outline(f, row);
            return;
        }
        const float headroom = prUiDisplay(f.ui).headroom;
        const auto peak = static_cast<std::uint16_t>(
            std::lround(std::clamp(static_cast<double>(headroom), 1.0, std::max(1.0, s.peak)) * 64));
        for (std::size_t i = 0; i < frame.lamps.size(); ++i) {
            const auto& light = frame.lamps[i];
            const Lamp lamp = lamp_of(s, light.level, peak, light.lit);
            const float margin = i == 0 ? 0 : frame.spread * (*s.cell_width + *s.gap) - *s.cell_width;
            const PrLayoutNode node = cell(f, row, margin, lamp.core);
            // Its glow cools with it, the square of its light; as the strip settles, it becomes the cell's at rest. The
            // rim is its colour inside its edge, round a core burning toward white (v1: src/view.cpp lampGlow).
            const double l = light.level / 255.0, a = light.lit / 255.0;
            const double strength = std::lerp(s.rest_glow_strength, s.glow_strength * l * l, a);
            const float reach = static_cast<float>(std::lerp(s.rest_glow_radius, s.glow_radius, a));
            const auto body = prColor16FromColor(lamp.body), core = prColor16FromColor(lamp.core);
            PrLayoutShadow rim{};
            rim.blur = *s.cell_width * 0.55f;
            rim.spread = *s.cell_width * 0.06f;
            rim.color = body;
            rim.inset = true;
            glow(f, node, lamp.body, strength, reach, std::memcmp(&body, &core, sizeof body) != 0 ? &rim : nullptr,
                 light.level >> 5);
        }
        if (frame.overflow != 0 && s.badge) declare_badge(f, row, frame.overflow);
    }

    bool wants_frame(double) const override { return animating_; }

private:
    bool is_still(const Frame& f) const {   // v1: src/view.cpp idleAnimation
        return spec_.still || !f.idle_animation(spec_.battery_idle_seconds);
    }

    bool read_curve(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* list = Reader::field(node, "curve");
        if (list == nullptr) return true;
        const auto* points = list->as_array();
        const auto number = [](const JsonValue& v, double& out) {
            if (const auto* d = std::get_if<double>(&v.data)) out = *d;
            else if (const auto* i = std::get_if<std::int64_t>(&v.data)) out = static_cast<double>(*i);
            else return false;
            return std::isfinite(out) && out >= 0 && out <= 1;
        };
        w::MotionCurve curve;
        for (std::size_t i = 0; points != nullptr && i < points->size(); ++i) {
            const auto* pair = (*points)[i].as_array();
            double at = 0, value = 0;
            if (pair == nullptr || pair->size() != 2 || !number((*pair)[0], at) || !number((*pair)[1], value) ||
                (!curve.empty() && at <= curve.back().first)) {
                curve.clear();
                break;
            }
            curve.emplace_back(at, value);
        }
        if (curve.size() < 2 || curve.size() > 64 || curve.front().first != 0 || curve.back().first != 1) {
            return r.fail(where + ".curve needs 2 to 64 points, [time, place], each 0 to 1, in time's order from 0 to 1");
        }
        next_.style.curve = std::move(curve);
        return true;
    }

    bool read_broken(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* given = Reader::field(node, "broken");
        if (given == nullptr) return true;
        std::optional<double> l, c, h;
        if (!r.number(*given, "l", 0, 1, l, where + ".broken") || !r.number(*given, "c", 0, 1, c, where + ".broken") ||
            !r.number(*given, "h", 0, 360, h, where + ".broken")) {
            return false;
        }
        if (!l || !c || !h) return r.fail(where + ".broken needs l, c and h");
        const double in[3] = {*l, *c, *h};
        double out[3] = {};
        prColorConvert(PrColorSpace_Oklch, PrColorSpace_Srgb, in, out);
        const auto channel = [](double v) { return static_cast<float>(std::clamp(v, 0.0, 1.0)); };
        next_.broken = PrColor{channel(out[0]), channel(out[1]), channel(out[2]), 1};
        return true;
    }

    bool read_badge(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* given = Reader::field(node, "badge");
        if (given == nullptr) return true;
        auto& b = next_.badge.emplace();
        const std::string at = where + ".badge";
        return b.label.read(r, *given, at) && r.text(*given, "prefix", b.prefix, at) && r.color(*given, "fill", b.fill, at) &&
               r.length(*given, "radius", b.radius, at) && r.length(*given, "padding_x", b.padding_x, at) &&
               r.length(*given, "padding_y", b.padding_y, at);
    }

    bool read_others(Reader& r, const JsonValue& node, const std::string& where) {
        const auto* list = Reader::field(node, "others");
        if (list == nullptr) return true;
        const auto* others = list->as_array();
        if (others == nullptr) return r.fail(where + ".others is not a list");
        for (std::size_t i = 0; i < others->size(); ++i) {
            Session other;
            if (!other.read(r, (*others)[i], where + ".others[" + std::to_string(i) + "]")) return false;
            next_.others.push_back(other);
        }
        return true;
    }

    float badge_width(Frame& f, unsigned over) const {
        if (!spec_.badge || over == 0) return 0;
        const auto& b = *spec_.badge;
        const auto role = b.label.role.value_or(PrKitTextRole_Meta);
        return f.advance(b.prefix + std::to_string(over), role) + 2 * b.padding_x.value_or(0);
    }

    PrLayoutNode cell(Frame& f, PrLayoutNode row, float margin_left, std::optional<PrColor> fill) const {
        PrKitBoxStyle style{};
        style.place.width = prKitPx(*spec_.cell_width);
        style.place.height = prKitPx(*spec_.cell_height);
        style.place.flex = PrKitFlex_Fixed;
        style.place.margin.left = margin_left;
        const PrLayoutNode node = prKitBox(f.kit, row, {}, style);
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& d) {
            if (fill) d.background = prColor16FromColor(*fill);
            for (auto& corner : d.radii) corner = prLayoutLengthPx(spec_.radius.value_or(0));
        });
        return node;
    }

    // The hollow cell: the cell at rest's size and place, its grey a stroke inside its edge, steady and never filled
    // (v1: src/view.cpp paintLostOutline).
    void declare_outline(Frame& f, PrLayoutNode row) const {
        const float width = spec_.outline_width.value_or(1);
        const PrLayoutNode node = cell(f, row, 0, std::nullopt);
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& d) {
            d.outlineStyle = PrDrawBorderStyle_Solid;
            d.outlineColor = prColor16FromColor(*spec_.off);
            d.outlineWidth = prLayoutUnitFromPx(width);
            d.outlineOffset = -d.outlineWidth;
        });
    }

    void declare_badge(Frame& f, PrLayoutNode row, unsigned over) const {
        const auto& b = *spec_.badge;
        PrKitBoxStyle style{};
        style.place.flex = PrKitFlex_Fixed;
        style.place.margin.left = *spec_.gap;
        style.padding.left = style.padding.right = b.padding_x.value_or(0);
        style.padding.top = style.padding.bottom = b.padding_y.value_or(0);
        const PrLayoutNode node = prKitBox(f.kit, row, {}, style);
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& d) {
            if (b.fill) d.background = prColor16FromColor(*b.fill);
            for (auto& corner : d.radii) corner = prLayoutLengthPx(b.radius.value_or(0));
        });
        LabelSpec label = b.label;
        label.text = b.prefix + std::to_string(over);
        if (!label.role) label.role = PrKitTextRole_Meta;
        (void)label.declare(f, node, 0, given_key().empty() ? std::string() : given_key() + ":badge");
    }

    // The glow round a node, and `rim`, painted inside it over its fill. `level`, when not negative, is its place in the
    // row's stacking order, so a brighter lamp's glow lies over a dimmer neighbour and never under it.
    void glow(Frame& f, PrLayoutNode node, PrColor color, double strength, float reach, const PrLayoutShadow* rim,
              int level) const {
        PrLayoutShadow list[3]{};
        std::uint32_t count = glow_shadows(list, color, strength, reach);
        if (rim != nullptr) list[count++] = *rim;
        if (count != 0) {
            f.restyle_decoration(node, [&](PrLayoutDecorationStyle& d) {
                d.shadows = prLayoutShadowIntern(f.tree, list, count);
            });
        }
        if (level >= 0) stack(f, node, level);
    }

    static void stack(Frame& f, PrLayoutNode node, int level) {
        f.restyle(node, [&](PrLayoutStyle& record) {
            auto box = prLayoutBoxStyleRecord(f.tree, record.groups[PrLayoutGroup_Box]);
            if (box.position == PrLayoutPosition_Static) box.position = PrLayoutPosition_Relative;
            box.zIndexed = 1;
            record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
            auto effect = prLayoutEffectStyleRecord(f.tree, record.groups[PrLayoutGroup_Effect]);
            effect.zIndex = level;
            record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &effect);
        });
    }

    Spec spec_, next_;
    bool committed_ = false;
    bool nudged_ = false;
    std::uint64_t nudged_at_ = 0;
    bool animating_ = false;
    std::optional<w::ScannerFrame> frame_;   // taken in this round and not drawn yet
    PrLayoutNode row_ = kPrLayoutNodeNone;
};

}  // namespace

std::unique_ptr<Element> make_scanner() { return std::make_unique<Scanner>(); }

}  // namespace nexus::app::window_prax
