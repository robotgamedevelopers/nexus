#include "reply_look.h"

#include <utility>

namespace nexus::app::window_prax {

namespace {

// Reads fields of one object, stopping at the first refused. Each leaves its place as it was when the field is absent.
class Fields {
public:
    Fields(Reader& r, const JsonValue& node, std::string where) : r_(r), node_(node), where_(std::move(where)) {}

    Fields& flag(const char* name, bool& out) {
        std::optional<bool> v;
        good_ = good_ && r_.flag(node_, name, v, where_);
        if (good_ && v) out = *v;
        return *this;
    }
    Fields& length(const char* name, float& out, double lo = 0.0) {
        std::optional<float> v;
        good_ = good_ && r_.length(node_, name, v, where_, lo);
        if (good_ && v) out = *v;
        return *this;
    }
    Fields& number(const char* name, double lo, double hi, float& out) {
        std::optional<float> v;
        good_ = good_ && r_.number(node_, name, lo, hi, v, where_);
        if (good_ && v) out = *v;
        return *this;
    }
    Fields& color(const char* name, PrColor& out) {
        std::optional<PrColor> v;
        good_ = good_ && r_.color(node_, name, v, where_);
        if (good_ && v) out = *v;
        return *this;
    }
    Fields& color(const char* name, std::optional<PrColor>& out) {
        good_ = good_ && r_.color(node_, name, out, where_);
        return *this;
    }
    Fields& text(const char* name, std::string& out) {
        good_ = good_ && r_.text(node_, name, out, where_);
        return *this;
    }
    // The object at `name`, none when it is absent; what is there and no object is refused.
    template <typename Read>
    Fields& object(const char* name, Read&& read) {
        if (!good_) return *this;
        const auto* value = Reader::field(node_, name);
        if (value == nullptr) return *this;
        const std::string at = where_ + "." + name;
        if (value->as_object() == nullptr) {
            good_ = r_.fail(at + " is not an object");
            return *this;
        }
        good_ = read(*value, at);
        return *this;
    }
    bool good() const { return good_; }

private:
    Reader& r_;
    const JsonValue& node_;
    std::string where_;
    bool good_ = true;
};

}  // namespace

bool ReplyLook::read(Reader& r, const JsonValue& node, const std::string& where) {
    *this = {};
    if (node.as_object() == nullptr) return r.fail(where + " is not an object");
    return Fields(r, node, where)
        .flag("markdown", markdown)
        .flag("keep_breaks", keep_breaks)
        .flag("headings_as_text", headings_as_text)
        .flag("bold", bold)
        .flag("prose", prose)
        .flag("images", images)
        .color("ink", ink)
        .color("link_ink", link_ink)
        .color("code_ink", code_ink)
        .object("message_inks", [&](const JsonValue& inks, const std::string& of) {
            for (const auto& [words, color] : *inks.as_object()) {
                const auto* s = color.as_string();
                const auto parsed = s != nullptr ? parse_color(*s) : std::nullopt;
                if (!parsed) return r.fail(of + " has a value that is not a colour");
                message_inks[words] = *parsed;
            }
            return true;
        })
        .number("width_percent", 0.01, 100, width_percent)
        .length("measure", measure)
        .length("column_inset", column_inset)
        .length("paragraph_gap", paragraph_gap)
        .length("heading_gap", heading_gap)
        .length("lead_gap", lead_gap)
        .length("item_gap", item_gap)
        .length("list_column", list_column)
        .length("list_gap", list_gap)
        .object("code", [&](const JsonValue& v, const std::string& at) {
            return Fields(r, v, at)
                .flag("chip", code.chip)
                .color("fill", code.fill)
                .length("padding", code.padding)
                .length("radius", code.radius)
                .number("size_offset", -kMaxTextSize, kMaxTextSize, code.size_offset)
                .number("line_height", 0.01, 100, code.line_height)
                .length("hanging", code.hanging)
                .good();
        })
        .object("quote", [&](const JsonValue& v, const std::string& at) {
            return Fields(r, v, at)
                .color("bar", quote.bar)
                .color("ink", quote.ink)
                .length("width", quote.width)
                .length("gap", quote.gap)
                .length("line_height", quote.line_height)
                .length("margin", quote.margin)
                .length("edge", quote.edge)
                .text("open", quote.open)
                .text("close", quote.close)
                .good();
        })
        .object("table", [&](const JsonValue& v, const std::string& at) {
            return Fields(r, v, at)
                .color("ink", table.ink)
                .color("link_ink", table.link_ink)
                .color("border", table.border)
                .color("header_fill", table.header_fill)
                .length("border_width", table.border_width)
                .length("padding_x", table.padding_x)
                .length("padding_y", table.padding_y)
                .length("radius", table.radius)
                .color("highlight_ink", table.highlight_ink)
                .color("highlight_fill", table.highlight_fill)
                .length("highlight_radius", table.highlight_radius)
                .length("highlight_padding", table.highlight_padding)
                .good();
        })
        .object("image", [&](const JsonValue& v, const std::string& at) {
            float most = 0.0f;
            const bool good =
                Fields(r, v, at)
                    .number("most", 0, 1000000, most)
                    .length("max_height", image.max_height)
                    .length("radius", image.radius)
                    .number("corner_share", 0, 0.5, image.corner_share)
                    .color("waiting_ink", image.waiting_ink)
                    .color("notice_ink", image.notice_ink)
                    .color("selected", image.selected)
                    .color("flash", image.flash)
                    .text("named", image.named)
                    .text("more", image.more)
                    .text("no_session", image.no_session)
                    .text("waiting", image.waiting)
                    .text("not_shown", image.not_shown)
                    .text("undecodable", image.undecodable)
                    .object("refusals", [&](const JsonValue& codes, const std::string& of) {
                        for (const auto& [code, words] : *codes.as_object()) {
                            const auto* s = words.as_string();
                            if (s == nullptr) return r.fail(of + "." + code + " is not text");
                            image.refusals[code] = *s;
                        }
                        return true;
                    })
                    .good();
            image.most = static_cast<std::size_t>(most);
            return good;
        })
        .object("glyph", [&](const JsonValue& v, const std::string& at) {
            return Fields(r, v, at)
                .number("peak", 1, 100, glyph.peak)
                .number("seconds", 0, 3600, glyph.seconds)
                .number("stagger", 0, 3600, glyph.stagger)
                .number("spacing", 0, 3600, glyph.spacing)
                .good();
        })
        .good();
}

}  // namespace nexus::app::window_prax
