#include "transcript.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace nexus::app::window {

namespace {

std::uint16_t read_be16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

std::uint16_t read_le16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::string base64_encode(const std::vector<std::uint8_t>& bytes) {
    static constexpr char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::uint32_t b0 = bytes[i];
        const std::uint32_t b1 = (i + 1 < bytes.size()) ? bytes[i + 1] : 0u;
        const std::uint32_t b2 = (i + 2 < bytes.size()) ? bytes[i + 2] : 0u;
        const std::uint32_t v = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(tbl[(v >> 18) & 63u]);
        out.push_back(tbl[(v >> 12) & 63u]);
        out.push_back((i + 1 < bytes.size()) ? tbl[(v >> 6) & 63u] : '=');
        out.push_back((i + 2 < bytes.size()) ? tbl[v & 63u] : '=');
    }
    return out;
}

std::string hex_encode_bytes(const std::vector<std::uint8_t>& bytes) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (std::uint8_t b : bytes) {
        out.push_back(hex[(b >> 4) & 0xFu]);
        out.push_back(hex[b & 0xFu]);
    }
    return out;
}

std::string html_escape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (char c : in) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

std::string rtf_escape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (char c : in) {
        if (c == '\\' || c == '{' || c == '}') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c == '\n') {
            out += "\\line ";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string trim_copy(std::string_view sv) {
    std::size_t a = 0;
    while (a < sv.size() && (sv[a] == ' ' || sv[a] == '\t' || sv[a] == '\r')) ++a;
    std::size_t b = sv.size();
    while (b > a && (sv[b - 1] == ' ' || sv[b - 1] == '\t' || sv[b - 1] == '\r')) --b;
    return std::string(sv.substr(a, b - a));
}

bool parse_inline_image_line(std::string_view line, std::string& out_alt, std::string& out_path) {
    const std::string t = trim_copy(line);
    if (t.size() < 6 || t[0] != '!' || t[1] != '[') return false;
    const std::size_t rb = t.find("](", 2);
    if (rb == std::string::npos || t.back() != ')') return false;
    out_alt = t.substr(2, rb - 2);
    out_path = t.substr(rb + 2, t.size() - (rb + 3));
    return !out_path.empty() && (out_path.front() == '/' || (out_path.size() > 2 && out_path[1] == ':'));
}

std::string replace_math_spans(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    std::size_t i = 0;
    while (i < in.size()) {
        if (in[i] == '`') {
            std::size_t end = in.find('`', i + 1);
            if (end != std::string_view::npos) {
                out.append(in.substr(i, end - i + 1));
                i = end + 1;
                continue;
            }
        }
        if (in[i] == '$') {
            const bool dbl = (i + 1 < in.size() && in[i + 1] == '$');
            const std::size_t dlen = dbl ? 2u : 1u;
            const std::size_t start = i + dlen;
            // Currency heuristic: `$5` or `$10` (digit immediately after opening `$` with no closing `$` math tokens)
            if (start < in.size() && in[start] != ' ') {
                const std::size_t close = dbl ? in.find("$$", start) : in.find('$', start);
                if (close != std::string_view::npos && close > start) {
                    const std::string_view body = in.substr(start, close - start);
                    const bool looks_currency =
                        !dbl && body.find('\\') == std::string_view::npos &&
                        std::all_of(body.begin(), body.end(), [](char ch) {
                            return (ch >= '0' && ch <= '9') || ch == '.' || ch == ',' || ch == ' ';
                        });
                    const bool followed_by_digit =
                        !dbl && (close + 1 < in.size()) && (in[close + 1] >= '0' && in[close + 1] <= '9');
                    if (!looks_currency && !followed_by_digit && body.back() != ' ') {
                        out += render_math_unicode(body);
                        i = close + dlen;
                        continue;
                    }
                }
            }
        }
        out.push_back(in[i]);
        ++i;
    }
    return out;
}

}  // namespace

PendingDashPattern compute_pending_dash_pattern(float size_x,
                                                float size_y,
                                                float stroke_width,
                                                float outer_radius,
                                                float dash_units,
                                                float gap_units,
                                                unsigned step) noexcept {
    PendingDashPattern out{};
    if (!(stroke_width > 0.0f) || !(size_x > stroke_width) || !(size_y > stroke_width) || !(dash_units > 0.0f)) {
        return out;
    }
    const float inset = stroke_width * 0.5f;
    const float w = size_x - stroke_width;
    const float h = size_y - stroke_width;
    const float r = std::clamp(outer_radius - inset, 0.0f, 0.5f * std::min(w, h));
    constexpr float kPi = 3.14159265358979323846f;
    const float perimeter = 2.0f * (w + h) - (8.0f - 2.0f * kPi) * r;
    if (!(perimeter > 0.0f)) return out;

    out.draw = true;
    out.width = stroke_width;
    out.inset = inset;
    out.radius = r;
    out.perimeter = perimeter;

    if (!(gap_units > 0.0f)) return out;
    const float dash0 = dash_units * stroke_width;
    const float gap0 = gap_units * stroke_width;
    const float nominal_period = dash0 + gap0;
    if (!(nominal_period > 0.0f)) return out;

    const float count = std::max(1.0f, std::round(perimeter / nominal_period));
    const float period = perimeter / count;
    const float dash = period * (dash0 / nominal_period);
    const float gap = period - dash;
    if (!(dash > 0.0f) || !(gap > 0.0f)) return out;

    out.dashed = true;
    out.count = count;
    out.period = period;
    out.dash = dash;
    out.gap = gap;
    out.dash_offset = -period * static_cast<float>(step % 64u) / 64.0f;
    return out;
}

const char* image_mime_type(ImageFormat fmt) noexcept {
    switch (fmt) {
    case ImageFormat::Png: return "image/png";
    case ImageFormat::Jpeg: return "image/jpeg";
    case ImageFormat::Gif: return "image/gif";
    case ImageFormat::Webp: return "image/webp";
    case ImageFormat::Unknown: return "application/octet-stream";
    }
    return "application/octet-stream";
}

ImageHeader inspect_image_header(const std::vector<std::uint8_t>& bytes) noexcept {
    ImageHeader hdr;
    if (bytes.size() >= 24 && bytes[0] == 0x89 && bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G' &&
        bytes[4] == 0x0D && bytes[5] == 0x0A && bytes[6] == 0x1A && bytes[7] == 0x0A) {
        hdr.format = ImageFormat::Png;
        hdr.width_px = read_be32(bytes.data() + 16);
        hdr.height_px = read_be32(bytes.data() + 20);
        return hdr;
    }
    if (bytes.size() >= 10 && bytes[0] == 'G' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == '8' &&
        (bytes[4] == '7' || bytes[4] == '9') && bytes[5] == 'a') {
        hdr.format = ImageFormat::Gif;
        hdr.width_px = read_le16(bytes.data() + 6);
        hdr.height_px = read_le16(bytes.data() + 8);
        return hdr;
    }
    if (bytes.size() >= 30 && bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == 'F' &&
        bytes[8] == 'W' && bytes[9] == 'E' && bytes[10] == 'B' && bytes[11] == 'P') {
        hdr.format = ImageFormat::Webp;
        if (bytes[12] == 'V' && bytes[13] == 'P' && bytes[14] == '8' && bytes[15] == 'X' && bytes.size() >= 30) {
            hdr.width_px = 1u + (static_cast<std::uint32_t>(bytes[24]) | (static_cast<std::uint32_t>(bytes[25]) << 8) |
                                 (static_cast<std::uint32_t>(bytes[26]) << 16));
            hdr.height_px = 1u + (static_cast<std::uint32_t>(bytes[27]) | (static_cast<std::uint32_t>(bytes[28]) << 8) |
                                  (static_cast<std::uint32_t>(bytes[29]) << 16));
        } else {
            hdr.width_px = 1;
            hdr.height_px = 1;
        }
        return hdr;
    }
    if (bytes.size() >= 4 && bytes[0] == 0xFF && bytes[1] == 0xD8) {
        hdr.format = ImageFormat::Jpeg;
        std::size_t i = 2;
        while (i + 4 < bytes.size()) {
            if (bytes[i] != 0xFF) break;
            const std::uint8_t marker = bytes[i + 1];
            if (marker == 0xD9 || marker == 0xDA) break;
            if (marker == 0x00 || (marker >= 0xD0 && marker <= 0xD7)) {
                i += 2;
                continue;
            }
            const std::uint16_t seg_len = read_be16(bytes.data() + i + 2);
            if (seg_len < 2 || i + 2 + seg_len > bytes.size()) break;
            if ((marker == 0xC0 || marker == 0xC2) && seg_len >= 7) {
                hdr.height_px = read_be16(bytes.data() + i + 5);
                hdr.width_px = read_be16(bytes.data() + i + 7);
                return hdr;
            }
            i += 2 + seg_len;
        }
        hdr.width_px = 1;
        hdr.height_px = 1;
        return hdr;
    }
    return hdr;
}

const ReplyImageSlot& ReplyImageCache::want(const std::string& key,
                                            std::string path,
                                            std::string blob_id,
                                            std::string alt,
                                            std::uint64_t frame) {
    auto it = slots_.find(key);
    if (it != slots_.end()) {
        it->second.last_drawn_frame = frame;
        return it->second;
    }
    ReplyImageSlot slot;
    slot.key = key;
    slot.path = std::move(path);
    slot.blob_id = std::move(blob_id);
    slot.alt = std::move(alt);
    slot.state = ReplyImageState::Wanted;
    slot.last_drawn_frame = frame;
    auto [inserted, ok] = slots_.emplace(key, std::move(slot));
    (void)ok;
    order_.push_back(key);
    return inserted->second;
}

std::vector<std::string> ReplyImageCache::issue_fetches() {
    std::vector<std::string> issued;
    std::size_t inflight = in_flight_count();
    for (const std::string& key : order_) {
        if (inflight >= kMaxInFlight) break;
        auto it = slots_.find(key);
        if (it == slots_.end()) continue;
        if (it->second.state == ReplyImageState::Wanted) {
            it->second.state = ReplyImageState::Fetching;
            ++inflight;
            issued.push_back(key);
        }
    }
    return issued;
}

void ReplyImageCache::deliver_blob(const std::string& key, std::vector<std::uint8_t> bytes) {
    auto it = slots_.find(key);
    if (it == slots_.end() || it->second.state != ReplyImageState::Fetching) return;
    const ImageHeader hdr = inspect_image_header(bytes);
    if (hdr.format == ImageFormat::Unknown || hdr.width_px == 0 || hdr.height_px == 0) {
        it->second.state = ReplyImageState::Refused;
        it->second.refusal_reason = "image payload did not decode cleanly";
        it->second.original_bytes.clear();
        return;
    }
    it->second.state = ReplyImageState::Shown;
    it->second.header = hdr;
    it->second.original_bytes = std::move(bytes);
    it->second.refusal_reason.clear();
}

void ReplyImageCache::deliver_refusal(const std::string& key, std::string reason) {
    auto it = slots_.find(key);
    if (it == slots_.end() || it->second.state != ReplyImageState::Fetching) return;
    it->second.state = ReplyImageState::Refused;
    it->second.refusal_reason = reason.empty() ? std::string("refused by server") : std::move(reason);
}

void ReplyImageCache::deliver_unreachable(const std::string& key, std::string reason) {
    auto it = slots_.find(key);
    if (it == slots_.end() || it->second.state != ReplyImageState::Fetching) return;
    ++it->second.tries;
    if (it->second.tries >= kMaxTries) {
        it->second.state = ReplyImageState::Refused;
        it->second.refusal_reason = reason.empty() ? std::string("server unreachable") : std::move(reason);
    } else {
        it->second.state = ReplyImageState::Wanted;
    }
}

void ReplyImageCache::trim(std::uint64_t current_frame) {
    while (held_bytes() > kMaxHeldBytes) {
        std::string victim;
        std::uint64_t oldest_frame = current_frame;
        for (const auto& kv : slots_) {
            if (kv.second.state == ReplyImageState::Shown && kv.second.last_drawn_frame < oldest_frame) {
                oldest_frame = kv.second.last_drawn_frame;
                victim = kv.first;
            }
        }
        if (victim.empty()) break;
        slots_.erase(victim);
        order_.erase(std::remove(order_.begin(), order_.end(), victim), order_.end());
    }
    while (slots_.size() > kMaxSlots && !order_.empty()) {
        const std::string oldest = order_.front();
        order_.erase(order_.begin());
        slots_.erase(oldest);
    }
}

void ReplyImageCache::sync_with_window(sync::WindowSync& win, std::uint64_t current_frame) {
    for (auto& kv : slots_) {
        ReplyImageSlot& slot = kv.second;
        if (slot.state == ReplyImageState::Fetching && !slot.blob_id.empty()) {
            auto blob = win.get_blob(slot.blob_id);
            if (blob.has_value()) {
                deliver_blob(slot.key, *blob);
            }
        }
    }
    const auto to_issue = issue_fetches();
    for (const std::string& key : to_issue) {
        const ReplyImageSlot* s = find(key);
        if (s == nullptr || s->blob_id.empty()) continue;
        auto existing = win.get_blob(s->blob_id);
        if (existing.has_value()) {
            deliver_blob(key, *existing);
        } else {
            (void)win.request_blob(s->blob_id);
        }
    }
    trim(current_frame);
}

const ReplyImageSlot* ReplyImageCache::find(const std::string& key) const noexcept {
    auto it = slots_.find(key);
    return it == slots_.end() ? nullptr : &it->second;
}

std::size_t ReplyImageCache::in_flight_count() const noexcept {
    std::size_t n = 0;
    for (const auto& kv : slots_) {
        if (kv.second.state == ReplyImageState::Fetching) ++n;
    }
    return n;
}

std::size_t ReplyImageCache::held_bytes() const noexcept {
    std::size_t n = 0;
    for (const auto& kv : slots_) {
        n += kv.second.original_bytes.size();
    }
    return n;
}

std::string render_math_unicode(std::string_view latex_source) {
    std::string s(latex_source);
    struct Sub {
        const char* from;
        const char* to;
    };
    static constexpr Sub subs[] = {
        {"\\leftrightarrow", "↔"}, {"\\Rightarrow", "⇒"}, {"\\rightarrow", "→"}, {"\\leftarrow", "←"},
        {"\\to", "→"},             {"\\le", "≤"},         {"\\ge", "≥"},         {"\\ne", "≠"},
        {"\\approx", "≈"},         {"\\equiv", "≡"},      {"\\times", "×"},      {"\\cdot", "·"},
        {"\\pm", "±"},             {"\\div", "÷"},        {"\\infty", "∞"},      {"\\alpha", "α"},
        {"\\beta", "β"},           {"\\gamma", "γ"},      {"\\delta", "δ"},      {"\\epsilon", "ε"},
        {"\\theta", "θ"},          {"\\lambda", "λ"},     {"\\mu", "μ"},         {"\\pi", "π"},
        {"\\sigma", "σ"},          {"\\omega", "ω"},      {"\\Delta", "Δ"},      {"\\Omega", "Ω"},
        {"\\sum", "∑"},            {"\\prod", "∏"},       {"\\int", "∫"},
    };
    for (const Sub& rule : subs) {
        std::size_t pos = 0;
        const std::size_t flen = std::strlen(rule.from);
        const std::size_t tlen = std::strlen(rule.to);
        while ((pos = s.find(rule.from, pos)) != std::string::npos) {
            s.replace(pos, flen, rule.to);
            pos += tlen;
        }
    }
    for (const char* cmd : {"\\text{", "\\mathrm{"}) {
        std::size_t pos = 0;
        const std::size_t clen = std::strlen(cmd);
        while ((pos = s.find(cmd, pos)) != std::string::npos) {
            const std::size_t end = s.find('}', pos + clen);
            if (end == std::string::npos) break;
            const std::string inner = s.substr(pos + clen, end - (pos + clen));
            s.replace(pos, end - pos + 1, inner);
            pos += inner.size();
        }
    }
    return trim_copy(s);
}

std::vector<TranscriptBlock> parse_transcript_markdown(std::uint64_t entry_id,
                                                       std::string_view markdown,
                                                       bool from_person,
                                                       bool queued_or_held) {
    std::vector<TranscriptBlock> blocks;
    std::size_t start = 0;
    std::size_t bidx = 0;
    bool in_fence = false;
    std::string fence_buf;
    std::size_t image_count = 0;

    while (start <= markdown.size()) {
        const std::size_t nl = markdown.find('\n', start);
        const std::string_view line = (nl == std::string_view::npos) ? markdown.substr(start) : markdown.substr(start, nl - start);
        const std::string trimmed = trim_copy(line);

        if (trimmed.rfind("```", 0) == 0) {
            if (!in_fence) {
                in_fence = true;
                fence_buf.clear();
            } else {
                TranscriptBlock b;
                b.entry_id = entry_id;
                b.block_index = bidx++;
                b.kind = TranscriptBlockKind::CodeBlock;
                b.from_person = from_person;
                b.queued_or_held = queued_or_held;
                b.raw_markdown = fence_buf;
                b.rendered_text = fence_buf;
                blocks.push_back(std::move(b));
                in_fence = false;
            }
        } else if (in_fence) {
            if (!fence_buf.empty()) fence_buf.push_back('\n');
            fence_buf.append(line.data(), line.size());
        } else if (!trimmed.empty()) {
            std::string alt, path;
            if (parse_inline_image_line(trimmed, alt, path) && image_count < ReplyImageCache::kMaxPerReply) {
                ++image_count;
                TranscriptBlock b;
                b.entry_id = entry_id;
                b.block_index = bidx++;
                b.kind = TranscriptBlockKind::ImagePoster;
                b.from_person = from_person;
                b.queued_or_held = queued_or_held;
                b.raw_markdown = trimmed;
                b.image_alt = alt;
                b.image_path = path;
                b.image_key = std::to_string(entry_id) + ":" + path;
                b.image_blob_id = path;
                b.rendered_text = alt.empty() ? path : (alt + " (" + path + ")");
                blocks.push_back(std::move(b));
            } else if (trimmed.size() >= 4 && trimmed.rfind("$$", 0) == 0 &&
                       trimmed.substr(trimmed.size() - 2) == "$$") {
                TranscriptBlock b;
                b.entry_id = entry_id;
                b.block_index = bidx++;
                b.kind = TranscriptBlockKind::MathDisplay;
                b.from_person = from_person;
                b.queued_or_held = queued_or_held;
                b.raw_markdown = trimmed;
                b.rendered_text = render_math_unicode(std::string_view(trimmed).substr(2, trimmed.size() - 4));
                blocks.push_back(std::move(b));
            } else {
                TranscriptBlock b;
                b.entry_id = entry_id;
                b.block_index = bidx++;
                b.from_person = from_person;
                b.queued_or_held = queued_or_held;
                b.raw_markdown = std::string(line);
                if (trimmed[0] == '#') {
                    b.kind = TranscriptBlockKind::Heading;
                    std::size_t h = 0;
                    while (h < trimmed.size() && trimmed[h] == '#') ++h;
                    b.rendered_text = replace_math_spans(trim_copy(std::string_view(trimmed).substr(h)));
                } else if (trimmed[0] == '>') {
                    b.kind = TranscriptBlockKind::Quote;
                    b.rendered_text = replace_math_spans(trim_copy(std::string_view(trimmed).substr(1)));
                } else if (trimmed.rfind("- ", 0) == 0 || trimmed.rfind("* ", 0) == 0) {
                    b.kind = TranscriptBlockKind::ListItem;
                    b.rendered_text = replace_math_spans(trim_copy(std::string_view(trimmed).substr(2)));
                } else {
                    b.kind = TranscriptBlockKind::Paragraph;
                    b.rendered_text = replace_math_spans(trimmed);
                }
                blocks.push_back(std::move(b));
            }
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return blocks;
}

Status quote_image_into_draft(DraftState& draft, const TranscriptBlock& image_block) {
    if (image_block.kind != TranscriptBlockKind::ImagePoster || image_block.image_path.empty()) {
        return Status::refused("quote_image_into_draft: target block is not an image");
    }
    QuotedImageRef ref;
    ref.path = image_block.image_path;
    ref.blob_id = image_block.image_blob_id.empty() ? image_block.image_path : image_block.image_blob_id;
    ref.alt = image_block.image_alt;
    ref.original_bytes = image_block.image_original_bytes;
    ref.header = image_block.image_header;
    draft.quoted_images.push_back(std::move(ref));
    // Preserve existing draft text unchanged; append structured reference marker cleanly if desired by caller,
    // keeping existing text intact and never mutating system clipboard.
    return Status::ok();
}

ClipboardBundle copy_image_at_original_resolution(const TranscriptBlock& image_block) {
    ClipboardBundle cb;
    if (image_block.kind != TranscriptBlockKind::ImagePoster) return cb;
    cb.has_content = true;
    cb.plain_text = image_block.image_alt.empty()
                        ? image_block.image_path
                        : (image_block.image_alt + " (" + image_block.image_path + ")");
    cb.markdown = "![" + image_block.image_alt + "](" + image_block.image_path + ")";
    const std::string mime = image_mime_type(image_block.image_header.format);
    if (!image_block.image_original_bytes.empty()) {
        const std::string b64 = base64_encode(image_block.image_original_bytes);
        cb.html = "<img src=\"data:" + mime + ";base64," + b64 + "\" alt=\"" + html_escape(image_block.image_alt) +
                  "\" width=\"" + std::to_string(image_block.image_header.width_px) + "\" height=\"" +
                  std::to_string(image_block.image_header.height_px) + "\" />";
        const char* blip = (image_block.image_header.format == ImageFormat::Jpeg) ? "\\jpegblip" : "\\pngblip";
        cb.rtf = "{\\rtf1\\ansi{\\pict" + std::string(blip) + "\\picw" +
                 std::to_string(image_block.image_header.width_px) + "\\pich" +
                 std::to_string(image_block.image_header.height_px) + " " +
                 hex_encode_bytes(image_block.image_original_bytes) + "}}";
        cb.images.push_back(CopiedImagePayload{
            image_block.image_alt,
            image_block.image_path,
            mime,
            image_block.image_header.width_px,
            image_block.image_header.height_px,
            image_block.image_original_bytes,
        });
    } else {
        cb.html = "<p>" + html_escape(cb.plain_text) + "</p>";
        cb.rtf = "{\\rtf1\\ansi " + rtf_escape(cb.plain_text) + "}";
    }
    return cb;
}

ClipboardBundle copy_mixed_selection(const TranscriptSelection& sel, const std::vector<TranscriptBlock>& blocks) {
    ClipboardBundle cb;
    if (!sel.active || blocks.empty()) return cb;
    const std::size_t first = std::min(sel.start_block, sel.end_block);
    const std::size_t last = std::min(blocks.size() - 1, std::max(sel.start_block, sel.end_block));
    if (first > last) return cb;

    cb.html = "<!DOCTYPE html><html><body>";
    cb.rtf = "{\\rtf1\\ansi ";
    bool any = false;
    for (std::size_t i = first; i <= last; ++i) {
        const TranscriptBlock& blk = blocks[i];
        if (blk.kind == TranscriptBlockKind::ImagePoster) {
            const ClipboardBundle single = copy_image_at_original_resolution(blk);
            if (!cb.plain_text.empty()) cb.plain_text += "\n\n";
            cb.plain_text += single.plain_text;
            if (!cb.markdown.empty()) cb.markdown += "\n\n";
            cb.markdown += single.markdown;
            cb.html += single.html;
            if (!single.images.empty()) {
                const auto& img = single.images.front();
                const char* blip = (blk.image_header.format == ImageFormat::Jpeg) ? "\\jpegblip" : "\\pngblip";
                cb.rtf += "{\\pict" + std::string(blip) + "\\picw" + std::to_string(img.width_px) + "\\pich" +
                          std::to_string(img.height_px) + " " + hex_encode_bytes(img.original_bytes) + "}\\par ";
                cb.images.push_back(img);
            } else {
                cb.rtf += rtf_escape(single.plain_text) + "\\par ";
            }
            any = true;
            continue;
        }
        std::string slice = blk.rendered_text;
        std::size_t c0 = 0;
        std::size_t c1 = slice.size();
        if (i == first && first == last) {
            c0 = std::min(sel.start_char, sel.end_char);
            c1 = std::min(slice.size(), std::max(sel.start_char, sel.end_char));
        } else if (i == first) {
            c0 = std::min(slice.size(), sel.start_block <= sel.end_block ? sel.start_char : sel.end_char);
        } else if (i == last) {
            c1 = std::min(slice.size(), sel.start_block <= sel.end_block ? sel.end_char : sel.start_char);
        }
        if (c1 < c0) c1 = c0;
        const std::string text_piece = slice.substr(c0, c1 - c0);
        if (!cb.plain_text.empty()) cb.plain_text += "\n";
        cb.plain_text += text_piece;
        if (!cb.markdown.empty()) cb.markdown += "\n\n";
        cb.markdown += (i == first && first == last) ? text_piece : blk.raw_markdown;
        cb.html += "<p>" + html_escape(text_piece) + "</p>";
        cb.rtf += rtf_escape(text_piece) + "\\par ";
        any = true;
    }
    cb.html += "</body></html>";
    cb.rtf += "}";
    cb.has_content = any;
    return cb;
}

std::pair<float, float> fit_image_poster_bounds(std::uint32_t img_w,
                                                std::uint32_t img_h,
                                                float max_col_width_pt,
                                                float display_scale,
                                                float zoom_k) noexcept {
    if (img_w == 0 || img_h == 0 || max_col_width_pt <= 0.0f) return {0.0f, 0.0f};
    const float dpr = std::max(1.0f, display_scale);
    const float native_w = static_cast<float>(img_w) / dpr;
    const float native_h = static_cast<float>(img_h) / dpr;
    const float max_h = 480.0f * zoom_k;
    float w = std::min(native_w, max_col_width_pt);
    float h = w * (native_h / native_w);
    if (h > max_h) {
        h = max_h;
        w = h * (native_w / native_h);
    }
    return {w, h};
}

bool AnimationPolicy::may_animate() const noexcept {
    if (!idle_animations || reduce_motion) return false;
    if (low_power_mode && battery_animation_idle_sec > 0.0 && time_since_input_sec >= battery_animation_idle_sec) {
        return false;
    }
    return true;
}

void KnightRiderBar::apply_sync_cursor(sync::CursorState state,
                                       std::uint32_t active_agents,
                                       bool suppressed_reset) noexcept {
    raw_state_ = state;
    agents_ = active_agents;
    if (state != sync::CursorState::Idle && state != sync::CursorState::None) {
        optimistic_working_ = false;
    }
    if (!suppressed_reset && raw_state_ == sync::CursorState::None && !optimistic_working_) {
        phase_sec_ = 0.0;
    }
    state_.cursor_state = optimistic_working_ && state == sync::CursorState::Idle ? sync::CursorState::Busy : raw_state_;
    state_.look = sync::cursor_look(state_.cursor_state);
    state_.lamp_count = std::max<std::uint32_t>(1, agents_);
}

void KnightRiderBar::apply_window_sync(const sync::WindowSync& win,
                                       std::uint64_t session_id,
                                       sync::LinkPhase phase,
                                       std::uint64_t heard_ms_ago) noexcept {
    std::uint32_t agents = 0;
    const sync::CursorState cs = sync::replicated_cursor_of(win, session_id, phase, heard_ms_ago, &agents);
    apply_sync_cursor(cs, agents);
}

void KnightRiderBar::on_optimistic_prompt_send() noexcept {
    optimistic_working_ = true;
    if (raw_state_ == sync::CursorState::Idle || raw_state_ == sync::CursorState::None) {
        state_.cursor_state = sync::CursorState::Busy;
        state_.look = sync::CursorLook::Pulse;
        state_.lamp_count = std::max<std::uint32_t>(1, state_.lamp_count);
    }
}

bool KnightRiderBar::on_nudge(bool has_queued_prompts) noexcept {
    nudge_timer_sec_ = 0.25;
    phase_sec_ = 0.0;
    direction_ = 1.0f;
    state_.nudge_flash = 1.0f;
    return has_queued_prompts;
}

void KnightRiderBar::tick(double dt_sec, const AnimationPolicy& anim) {
    if (dt_sec < 0.0) dt_sec = 0.0;
    const bool blue_pulse = (state_.look == sync::CursorLook::Pulse);
    const std::uint32_t count = std::max<std::uint32_t>(1, state_.lamp_count);
    state_.lamp_levels.assign(count, 0.0f);

    if (nudge_timer_sec_ > 0.0) {
        nudge_timer_sec_ = std::max(0.0, nudge_timer_sec_ - dt_sec);
        state_.nudge_flash = static_cast<float>(nudge_timer_sec_ / 0.25);
    } else {
        state_.nudge_flash = 0.0f;
    }

    if (!blue_pulse) {
        state_.animating = false;
        state_.lit_level = (state_.look == sync::CursorLook::Red || state_.look == sync::CursorLook::Grey) ? 1.0f : 0.0f;
        if (state_.nudge_flash > 0.0f && state_.look == sync::CursorLook::Grey) {
            state_.lamp_levels[0] = state_.nudge_flash;
        }
        return;
    }

    // R239 + Section 08: When animation is suppressed, hold lit_level at 1.0 (NEVER degrade blue Pulse to Grey!).
    if (!anim.may_animate()) {
        state_.animating = false;
        state_.lit_level = 1.0f;
        std::fill(state_.lamp_levels.begin(), state_.lamp_levels.end(), 1.0f);
        return;
    }

    state_.animating = true;
    phase_sec_ += dt_sec;
    constexpr double kPi = 3.14159265358979323846;
    if (count == 1) {
        // Single lamp breathes every 1.5 seconds between 0.35 and 1.0.
        const double cyc = 0.5 - 0.5 * std::cos(2.0 * kPi * (phase_sec_ / 1.5));
        state_.lit_level = static_cast<float>(0.35 + 0.65 * cyc);
        state_.scan_pos = 0.0f;
        state_.lamp_levels[0] = std::max(state_.lit_level, state_.nudge_flash);
        return;
    }

    // Multi-lamp Knight Rider bounce sweep with cosine deceleration at ends.
    const double sweep_period = std::max(0.8, 0.32 * static_cast<double>(count));
    const double u = std::fmod(phase_sec_, sweep_period) / sweep_period;
    const double tri = 0.5 - 0.5 * std::cos(2.0 * kPi * u);
    state_.scan_pos = static_cast<float>(tri * static_cast<double>(count - 1));
    state_.lit_level = 1.0f;
    for (std::uint32_t i = 0; i < count; ++i) {
        const float dist = std::abs(static_cast<float>(i) - state_.scan_pos);
        const float glow = std::max(0.15f, 1.0f - dist * 0.55f);
        state_.lamp_levels[i] = std::max(glow, state_.nudge_flash);
    }
}

}  // namespace nexus::app::window
