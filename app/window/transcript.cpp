#include "../common/peer_question.h"
#include "transcript.h"
#include "reply_image_id.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <set>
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

void append_rtf_utf16_unit(std::string& out, std::uint16_t unit) {
    const std::int16_t signed_u = static_cast<std::int16_t>(unit);
    out += "\\u";
    out += std::to_string(static_cast<int>(signed_u));
    out.push_back('?');
}

std::string rtf_escape(std::string_view in) {
    std::string out;
    out.reserve(in.size() * 2 + 16);
    for (std::size_t i = 0; i < in.size();) {
        const unsigned char b0 = static_cast<unsigned char>(in[i]);
        if (b0 < 0x80) {
            if (b0 == '\\' || b0 == '{' || b0 == '}') {
                out.push_back('\\');
                out.push_back(static_cast<char>(b0));
            } else if (b0 == '\n') {
                out += "\\line ";
            } else if (b0 == '\r') {
                // ignore CR in CRLF
            } else if (b0 == '\t') {
                out += "\\tab ";
            } else if (b0 < 0x20 || b0 == 0x7F) {
                out.push_back(' ');
            } else {
                out.push_back(static_cast<char>(b0));
            }
            ++i;
            continue;
        }
        std::uint32_t cp = 0xFFFDu;
        std::size_t adv = 1;
        if ((b0 & 0xE0u) == 0xC0u && i + 1 < in.size()) {
            const unsigned char b1 = static_cast<unsigned char>(in[i + 1]);
            if ((b1 & 0xC0u) == 0x80u) {
                const std::uint32_t cand = ((static_cast<std::uint32_t>(b0) & 0x1Fu) << 6) |
                                           (static_cast<std::uint32_t>(b1) & 0x3Fu);
                if (cand >= 0x80u) {
                    cp = cand;
                    adv = 2;
                }
            }
        } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < in.size()) {
            const unsigned char b1 = static_cast<unsigned char>(in[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(in[i + 2]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
                const std::uint32_t cand = ((static_cast<std::uint32_t>(b0) & 0x0Fu) << 12) |
                                           ((static_cast<std::uint32_t>(b1) & 0x3Fu) << 6) |
                                           (static_cast<std::uint32_t>(b2) & 0x3Fu);
                if (cand >= 0x800u && (cand < 0xD800u || cand > 0xDFFFu)) {
                    cp = cand;
                    adv = 3;
                }
            }
        } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < in.size()) {
            const unsigned char b1 = static_cast<unsigned char>(in[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(in[i + 2]);
            const unsigned char b3 = static_cast<unsigned char>(in[i + 3]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u && (b3 & 0xC0u) == 0x80u) {
                const std::uint32_t cand = ((static_cast<std::uint32_t>(b0) & 0x07u) << 18) |
                                           ((static_cast<std::uint32_t>(b1) & 0x3Fu) << 12) |
                                           ((static_cast<std::uint32_t>(b2) & 0x3Fu) << 6) |
                                           (static_cast<std::uint32_t>(b3) & 0x3Fu);
                if (cand >= 0x10000u && cand <= 0x10FFFFu) {
                    cp = cand;
                    adv = 4;
                }
            }
        }
        i += adv;
        if (cp <= 0xFFFFu) {
            append_rtf_utf16_unit(out, static_cast<std::uint16_t>(cp));
        } else {
            const std::uint32_t v = cp - 0x10000u;
            const std::uint16_t hi = static_cast<std::uint16_t>(0xD800u + (v >> 10));
            const std::uint16_t lo = static_cast<std::uint16_t>(0xDC00u + (v & 0x3FFu));
            append_rtf_utf16_unit(out, hi);
            append_rtf_utf16_unit(out, lo);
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
    return !out_path.empty();
}

struct CodeSpan {
    std::size_t open;
    std::size_t close;
    std::size_t length;
};

std::vector<CodeSpan> inline_code_spans(std::string_view text) {
    if (text.find('`') == std::string_view::npos) return {};
    struct Delimiter {
        std::size_t begin;
        std::size_t length;
        std::size_t next = std::string_view::npos;
    };
    std::vector<Delimiter> delimiters;
    for (auto begin = text.find('`'); begin != std::string_view::npos;) {
        auto end = text.find_first_not_of("`", begin);
        if (end == std::string_view::npos) end = text.size();
        delimiters.push_back({begin, end - begin});
        begin = text.find('`', end);
    }
    std::map<std::size_t, std::size_t> last;
    for (std::size_t i = delimiters.size(); i-- > 0;) {
        auto [position, inserted] = last.emplace(delimiters[i].length, i);
        if (!inserted) {
            delimiters[i].next = position->second;
            position->second = i;
        }
    }
    std::vector<CodeSpan> spans;
    for (std::size_t i = 0; i < delimiters.size(); ++i) {
        const auto& open = delimiters[i];
        if (open.next == std::string_view::npos) continue;
        auto preceding = open.begin;
        while (preceding > 0 && text[preceding - 1] == '\\') --preceding;
        if ((open.begin - preceding) % 2 != 0) continue;
        spans.push_back({open.begin, delimiters[open.next].begin, open.length});
        i = open.next;
    }
    return spans;
}

struct MarkdownFence {
    char marker = 0;
    std::size_t length = 0;
};

bool advance_markdown_fence(std::string_view line, MarkdownFence& state) noexcept {
    if (line.empty() || (line.front() != '`' && line.front() != '~')) return false;
    const auto marker = line.front();
    auto length = line.find_first_not_of(marker);
    if (length == std::string_view::npos) length = line.size();
    if (length < 3) return false;
    const auto info = line.substr(length);
    if (state.length == 0) {
        if (marker == '`' && info.find('`') != std::string_view::npos) return false;
        state = {marker, length};
        return true;
    }
    if (state.marker != marker || length < state.length ||
        info.find_first_not_of(" \t\r") != std::string_view::npos) return false;
    state = {};
    return true;
}

std::string replace_math_spans(std::string_view in) {
    std::string out;
    out.reserve(in.size());
    const auto code = inline_code_spans(in);
    auto span = code.begin();
    std::size_t i = 0;
    while (i < in.size()) {
        if (span != code.end() && i == span->open) {
            const auto end = span->close + span->length;
            out.append(in.substr(i, end - i));
            i = end;
            ++span;
            continue;
        }
        if (in[i] == '\\' && i + 1 < in.size() && in[i + 1] == '$') {
            out.append(in.substr(i, 2));
            i += 2;
            continue;
        }
        if (in[i] == '$') {
            const bool dbl = (i + 1 < in.size() && in[i + 1] == '$');
            const std::size_t dlen = dbl ? 2u : 1u;
            const std::size_t start = i + dlen;
            // Currency heuristic: `$5` or `$10` (digit immediately after opening `$` with no closing `$` math tokens)
            if (start < in.size() && in[start] != ' ') {
                const std::size_t close = dbl ? in.find("$$", start) : in.find('$', start);
                if (close != std::string_view::npos && close > start &&
                    (span == code.end() || close < span->open)) {
                    const std::string_view body = in.substr(start, close - start);
                    const bool looks_currency =
                        !dbl && body.find('\\') == std::string_view::npos &&
                        std::all_of(body.begin(), body.end(), [](char ch) {
                            return (ch >= '0' && ch <= '9') || ch == '.' || ch == ',' || ch == ' ';
                        });
                    const bool followed_by_digit =
                        !dbl && (close + 1 < in.size()) && (in[close + 1] >= '0' && in[close + 1] <= '9');
                    if (!looks_currency && !followed_by_digit && body.back() != ' ') {
                        // v1 #1206 parity: a span nothing converts (unknown command, plain $x$)
                        // keeps its dollars, exactly as written.
                        const std::string rendered = render_math_unicode(body);
                        if (rendered == trim_copy(body)) out.append(in.substr(i, close + dlen - i));
                        else out += rendered;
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
    newest_frame_ = std::max(newest_frame_, frame);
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
    auto at = order_.begin();
    for (; at != order_.end() && inflight < kMaxInFlight; ++at) {
        const auto it = slots_.find(*at);
        if (it == slots_.end() || it->second.state != ReplyImageState::Wanted) continue;
        it->second.state = ReplyImageState::Fetching;
        ++inflight;
        issued.push_back(*at);
    }
    order_.erase(order_.begin(), at);
    return issued;
}

void ReplyImageCache::deliver_blob(const std::string& key, std::vector<std::uint8_t> bytes) {
    auto it = slots_.find(key);
    if (it == slots_.end() || it->second.state != ReplyImageState::Fetching) return;
    const ImageHeader hdr = inspect_image_header(bytes);
    if (hdr.format == ImageFormat::Unknown || hdr.width_px == 0 || hdr.height_px == 0) {
        it->second.state = ReplyImageState::Refused;
        it->second.refusal_reason = "not-image";  // a code: scripts/views/reply_images.star words it
        it->second.original_bytes.clear();
        return;
    }
    it->second.state = ReplyImageState::Shown;
    it->second.header = hdr;
    it->second.original_bytes = std::move(bytes);
    it->second.version = ++versions_;
    it->second.refusal_reason.clear();
}

void ReplyImageCache::deliver_refusal(const std::string& key, std::string reason) {
    auto it = slots_.find(key);
    if (it == slots_.end() || it->second.state != ReplyImageState::Fetching) return;
    it->second.state = ReplyImageState::Refused;
    it->second.refusal_reason = reason.empty() ? std::string("refused") : std::move(reason);
}

void ReplyImageCache::deliver_unreachable(const std::string& key, std::string reason) {
    auto it = slots_.find(key);
    if (it == slots_.end() || it->second.state != ReplyImageState::Fetching) return;
    ++it->second.tries;
    if (it->second.tries >= kMaxTries) {
        it->second.state = ReplyImageState::Refused;
        it->second.refusal_reason = reason.empty() ? std::string("unreachable") : std::move(reason);
    } else {
        it->second.state = ReplyImageState::Wanted;
        order_.push_back(key);
    }
}

void ReplyImageCache::trim() {
    // The slots in `state` that the newest frame did not draw, the least recently drawn first.
    const auto unseen = [&](ReplyImageState state) {
        std::vector<const ReplyImageSlot*> out;
        for (const auto& [key, slot] : slots_) {
            (void)key;
            if (slot.state == state && slot.last_drawn_frame != newest_frame_) out.push_back(&slot);
        }
        std::sort(out.begin(), out.end(), [](const auto* a, const auto* b) {
            return a->last_drawn_frame != b->last_drawn_frame ? a->last_drawn_frame < b->last_drawn_frame : a->key < b->key;
        });
        return out;
    };
    std::size_t held = held_bytes();
    if (held > kMaxHeldBytes) {
        for (const auto* slot : unseen(ReplyImageState::Shown)) {
            if (held <= kMaxHeldBytes) break;
            held -= slot->original_bytes.size();
            slots_.erase(std::string(slot->key));
        }
    }
    if (slots_.size() > kMaxSlots) {
        for (const auto* slot : unseen(ReplyImageState::Refused)) {
            if (slots_.size() <= kMaxSlots) break;
            slots_.erase(std::string(slot->key));
        }
    }
}

void ReplyImageCache::sync_with_window(sync::WindowSync& win) {
    // A reply's image is the slot's alone once it is here: the sync keeps no second copy, and asked for again it is read
    // from its file again. Any other blob is one the server published, and stays.
    const auto of_a_reply = [](const std::string& blob_id) {
        return blob_id.compare(0, sync::kReplyImageBlobPrefix.size(), sync::kReplyImageBlobPrefix) == 0;
    };
    for (auto& kv : slots_) {
        ReplyImageSlot& slot = kv.second;
        if (slot.state != ReplyImageState::Fetching || slot.blob_id.empty()) continue;
        // The server's reason is a code; the window words it (scripts/views/reply_images.star).
        auto refusal = win.blob_refusal(slot.blob_id);
        auto blob = of_a_reply(slot.blob_id) ? win.take_blob(slot.blob_id) : win.get_blob(slot.blob_id);
        if (blob.has_value()) deliver_blob(slot.key, std::move(*blob));
        else if (refusal && *refusal == "link-lost") deliver_unreachable(slot.key, "");
        else if (refusal) deliver_refusal(slot.key, std::move(*refusal));
    }
    for (const std::string& key : issue_fetches()) {
        ReplyImageSlot& slot = slots_.at(key);
        if (slot.blob_id.empty()) continue;
        if (of_a_reply(slot.blob_id)) {
            (void)win.take_blob(slot.blob_id);   // what came for an ask since forgotten is not this one's answer
        } else if (auto existing = win.get_blob(slot.blob_id)) {
            deliver_blob(key, std::move(*existing));
            continue;
        }
        if (!win.request_blob(slot.blob_id).is_ok()) {
            slot.state = ReplyImageState::Wanted;   // the link took nothing now: asked on a later tick
            order_.push_back(key);
        }
    }
    trim();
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
        {"\\leq", "≤"},            {"\\geq", "≥"},         {"\\neq", "≠"},         {"\\gets", "←"},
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
            const auto end = pos + flen;
            if (end < s.size() && ((s[end] >= 'a' && s[end] <= 'z') || (s[end] >= 'A' && s[end] <= 'Z'))) {
                pos = end;
            } else {
                s.replace(pos, flen, rule.to);
                pos += tlen;
            }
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

namespace {

// "N. text" / "N) text" ordered list marker (ui-spec 4.4.5): digits, '.' or ')', a space.
std::size_t ordered_list_marker_len(std::string_view line) {
    std::size_t i = 0;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') ++i;
    if (i == 0 || i + 1 >= line.size()) return 0;
    if ((line[i] != '.' && line[i] != ')') || line[i + 1] != ' ') return 0;
    return i + 2;
}

TranscriptBlock parse_transcript_line(std::string_view trimmed, bool from_person, bool allow_image) {
    TranscriptBlock b;
    if (allow_image && trimmed.rfind("![", 0) == 0 &&
        parse_inline_image_line(trimmed, b.image_alt, b.image_path)) {
        const auto& path = b.image_path;
        if (path.front() == '/' || (path.size() > 2 && path[1] == ':')) {
            b.kind = TranscriptBlockKind::ImagePoster;
        } else if (!from_person && path.find_first_of(":\\()") == path.npos) {
            // A relative destination needs a trusted workspace to name a blob.
            // Until that is available, display the reference as selectable text.
            b.kind = TranscriptBlockKind::ImageFallback;
        }
        if (b.kind != TranscriptBlockKind::Paragraph) {
            b.rendered_text = b.image_alt.empty() ? path : (b.image_alt + " (" + path + ")");
            return b;
        }
        b.image_alt.clear();
        b.image_path.clear();
    }
    if (!from_person && trimmed.size() >= 4 && trimmed.rfind("$$", 0) == 0 &&
        trimmed.substr(trimmed.size() - 2) == "$$") {
        b.kind = TranscriptBlockKind::MathDisplay;
        b.rendered_text = render_math_unicode(trimmed.substr(2, trimmed.size() - 4));
        return b;
    }
    const auto draw_text = [&](std::string_view raw) {
        // A person's bubble draws what was typed (v1 #1206): no math conversion.
        return from_person ? std::string(raw) : replace_math_spans(raw);
    };
    if (trimmed[0] == '#') {
        b.kind = TranscriptBlockKind::Heading;
        std::size_t h = 0;
        while (h < trimmed.size() && trimmed[h] == '#') ++h;
        b.rendered_text = draw_text(trim_copy(std::string_view(trimmed).substr(h)));
    } else if (trimmed[0] == '>') {
        b.kind = TranscriptBlockKind::Quote;
        const auto body = trimmed.find_first_not_of("> \t");
        b.rendered_text = body == std::string_view::npos ? std::string{} : draw_text(trim_copy(trimmed.substr(body)));
    } else if (trimmed.rfind("- ", 0) == 0 || trimmed.rfind("* ", 0) == 0) {
        b.kind = TranscriptBlockKind::ListItem;
        b.rendered_text = draw_text(trim_copy(std::string_view(trimmed).substr(2)));
    } else if (const std::size_t marker = ordered_list_marker_len(trimmed); marker != 0) {
        b.kind = TranscriptBlockKind::ListItem;
        b.rendered_text = draw_text(trim_copy(trimmed.substr(marker)));
    } else {
        b.kind = TranscriptBlockKind::Paragraph;
        b.rendered_text = draw_text(trimmed);
    }
    return b;
}

}  // namespace

std::vector<TranscriptBlock> parse_transcript_markdown(std::uint64_t entry_id,
                                                       std::string_view markdown,
                                                       bool from_person,
                                                       bool queued_or_held,
                                                       std::uint64_t session_id) {
    std::vector<TranscriptBlock> blocks;
    std::size_t start = 0;
    MarkdownFence fence;
    std::size_t fence_lines = 0;
    std::string fence_buf;
    std::size_t image_count = 0;
    // Only adjacent AI paragraphs or quotes of the same kind share a block.
    bool join_next = false;

    while (start <= markdown.size()) {
        const std::size_t nl = markdown.find('\n', start);
        const std::string_view line = (nl == std::string_view::npos) ? markdown.substr(start) : markdown.substr(start, nl - start);
        const std::string trimmed = trim_copy(line);

        if (trimmed.empty()) join_next = false;
        if (advance_markdown_fence(trimmed, fence)) {
            join_next = false;
            if (fence.length != 0) {
                fence_lines = 0;
                fence_buf.clear();
            } else {
                TranscriptBlock b;
                b.entry_id = entry_id;
                b.block_index = blocks.size();
                b.kind = TranscriptBlockKind::CodeBlock;
                b.from_person = from_person;
                b.queued_or_held = queued_or_held;
                b.raw_markdown = fence_buf;
                b.rendered_text = fence_buf;
                blocks.push_back(std::move(b));
            }
        } else if (fence.length != 0) {
            if (fence_lines++ != 0) fence_buf.push_back('\n');
            fence_buf.append(line.data(), line.size());
        } else if (!trimmed.empty()) {
            TranscriptBlock block = parse_transcript_line(trimmed, from_person,
                image_count < ReplyImageCache::kMaxPerReply);
            block.entry_id = entry_id;
            block.block_index = blocks.size();
            block.from_person = from_person;
            block.queued_or_held = queued_or_held;
            block.raw_markdown = block.kind == TranscriptBlockKind::ImagePoster ||
                                 block.kind == TranscriptBlockKind::MathDisplay ? trimmed : std::string(line);
            if (block.kind == TranscriptBlockKind::ImagePoster) {
                ++image_count;
                if (session_id != 0) {
                    block.image_blob_id = sync::reply_image_blob_id(session_id, block.image_path);
                    block.image_key = std::to_string(entry_id) + ":" + block.image_blob_id;
                } else {
                    block.image_key = std::to_string(entry_id) + ":" + block.image_path;
                }
            }
            const bool joinable = !from_person && (block.kind == TranscriptBlockKind::Paragraph ||
                                                  block.kind == TranscriptBlockKind::Quote);
            if (join_next && joinable && blocks.back().kind == block.kind) {
                blocks.back().rendered_text += " " + block.rendered_text;
                blocks.back().raw_markdown += "\n" + block.raw_markdown;
            } else {
                blocks.push_back(std::move(block));
            }
            join_next = joinable;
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
        cb.rtf = "{\\rtf1\\ansi\\uc1{\\pict" + std::string(blip) + "\\picw" +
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
        cb.rtf = "{\\rtf1\\ansi\\uc1 " + rtf_escape(cb.plain_text) + "}";
    }
    return cb;
}

ClipboardBundle copy_mixed_selection(const TranscriptSelection& sel, const std::vector<TranscriptBlock>& blocks) {
    ClipboardBundle cb;
    if (!sel.active || blocks.empty()) return cb;

    std::size_t first_block = sel.start_block;
    std::size_t first_char = sel.start_char;
    std::size_t last_block = sel.end_block;
    std::size_t last_char = sel.end_char;
    if (first_block > last_block || (first_block == last_block && first_char > last_char)) {
        std::swap(first_block, last_block);
        std::swap(first_char, last_char);
    }
    if (first_block >= blocks.size()) return cb;
    if (last_block >= blocks.size()) {
        last_block = blocks.size() - 1;
        last_char = blocks[last_block].rendered_text.size();
    }

    std::string html_body;
    std::string rtf_body;
    bool any = false;
    for (std::size_t i = first_block; i <= last_block; ++i) {
        const TranscriptBlock& blk = blocks[i];
        if (blk.kind == TranscriptBlockKind::ImagePoster) {
            const ClipboardBundle single = copy_image_at_original_resolution(blk);
            if (!cb.plain_text.empty()) cb.plain_text += "\n\n";
            cb.plain_text += single.plain_text;
            if (!cb.markdown.empty()) cb.markdown += "\n\n";
            cb.markdown += single.markdown;
            html_body += single.html;
            if (!single.images.empty()) {
                const auto& img = single.images.front();
                const char* blip = (blk.image_header.format == ImageFormat::Jpeg) ? "\\jpegblip" : "\\pngblip";
                rtf_body += "{\\pict" + std::string(blip) + "\\picw" + std::to_string(img.width_px) + "\\pich" +
                            std::to_string(img.height_px) + " " + hex_encode_bytes(img.original_bytes) + "}\\par ";
                cb.images.push_back(img);
            } else {
                rtf_body += rtf_escape(single.plain_text) + "\\par ";
            }
            any = true;
            continue;
        }
        const std::string& slice = blk.rendered_text;
        const std::size_t c0 = (i == first_block) ? std::min(slice.size(), first_char) : 0;
        std::size_t c1 = (i == last_block) ? std::min(slice.size(), last_char) : slice.size();
        if (c1 < c0) c1 = c0;
        const bool is_full_block = (c0 == 0 && c1 == slice.size()) && (!slice.empty() || first_block < last_block);
        const std::string text_piece = slice.substr(c0, c1 - c0);
        if (!is_full_block && text_piece.empty()) continue;

        if (!cb.plain_text.empty()) cb.plain_text += "\n";
        cb.plain_text += text_piece;
        if (!cb.markdown.empty()) cb.markdown += "\n\n";
        cb.markdown += (is_full_block && !blk.raw_markdown.empty()) ? blk.raw_markdown : text_piece;
        html_body += "<p>" + html_escape(text_piece) + "</p>";
        rtf_body += rtf_escape(text_piece) + "\\par ";
        any = true;
    }
    if (!any) return ClipboardBundle{};
    cb.html = "<!DOCTYPE html><html><body>" + html_body + "</body></html>";
    cb.rtf = "{\\rtf1\\ansi\\uc1 " + rtf_body + "}";
    cb.has_content = true;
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

std::string short_agent_model_name(std::string_view model) {
    if (model.size() >= 4u && model.substr(model.size() - 4u) == "[1m]") {
        model.remove_suffix(4u);
    }
    constexpr std::string_view kClaudePfx = "claude-";
    if (model.size() <= kClaudePfx.size() || model.substr(0, kClaudePfx.size()) != kClaudePfx) {
        return std::string(model);
    }
    std::string_view rest = model.substr(kClaudePfx.size());
    std::vector<std::string> words;
    std::vector<std::string> nums;
    while (!rest.empty()) {
        const std::size_t dash = rest.find('-');
        const std::string_view part = (dash == std::string_view::npos) ? rest : rest.substr(0, dash);
        if (!part.empty()) {
            const bool all_digit = std::all_of(part.begin(), part.end(), [](unsigned char ch) {
                return std::isdigit(ch) != 0;
            });
            if (all_digit) {
                if (part.size() < 8u) nums.emplace_back(part);
            } else {
                std::string w(part);
                w[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(w[0])));
                words.push_back(std::move(w));
            }
        }
        if (dash == std::string_view::npos) break;
        rest.remove_prefix(dash + 1u);
    }
    std::string out;
    for (const std::string& w : words) {
        if (!out.empty()) out.push_back(' ');
        out += w;
    }
    if (!nums.empty()) {
        if (!out.empty()) out.push_back(' ');
        for (std::size_t i = 0; i < nums.size(); ++i) {
            if (i > 0) out.push_back('.');
            out += nums[i];
        }
    }
    return out;
}

std::string format_agents_table(const sync::SessionAgentsRecord& rec,
                                const std::map<std::string, std::string>& default_efforts,
                                const std::vector<std::string>& catalog_order) {
    constexpr std::string_view kUnknown = "\xE2\x80\x94";  // "—"
    const std::uint32_t total = std::min(rec.total_agents, sync::kMaxActiveAgents);
    if (total == 0u) return "No agents at work";

    const auto clean_choice = [](std::string_view v) -> std::string {
        return (v == "default" || v == "selected") ? std::string{} : std::string(v);
    };

    std::vector<std::string> order;
    order.reserve(catalog_order.size());
    for (const std::string& m : catalog_order) {
        if (!m.empty() && m != "default") order.push_back(m);
    }

    std::string parent_model = clean_choice(rec.parent_model);
    std::string parent_effort = clean_choice(rec.parent_effort);
    if (parent_model.empty() && !order.empty()) {
        parent_model = order.front();
    }
    if (!parent_model.empty() && !order.empty() &&
        std::find(order.begin(), order.end(), parent_model) == order.end() &&
        std::all_of(parent_model.begin(), parent_model.end(),
                    [](unsigned char ch) { return std::isalpha(ch) != 0; })) {
        const std::string prefix = parent_model + "-";
        for (const std::string& cand : order) {
            if (cand.rfind(prefix, 0) == 0) {
                parent_model = cand;
                break;
            }
        }
    }
    if (parent_effort.empty() && !parent_model.empty()) {
        const auto dit = default_efforts.find(parent_model);
        if (dit != default_efforts.end()) {
            parent_effort = clean_choice(dit->second);
        }
        if (parent_effort.empty() && rec.harness == "muse" && parent_model.rfind("muse-", 0) == 0) {
            parent_effort = "high";
        }
    }

    std::map<std::string, std::map<std::string, std::uint32_t>> rows;
    std::set<std::string> seen_levels;
    const auto add_agent = [&](const std::string& raw_model, const std::string& raw_effort) {
        std::string model = raw_model;
        if (model == "default" && !order.empty()) model = order.front();
        std::string effort = raw_effort;
        if (!model.empty() && effort.empty()) {
            const auto dit = default_efforts.find(model);
            if (dit != default_efforts.end()) effort = dit->second;
        }
        const std::string name = model.empty() ? std::string(kUnknown) : short_agent_model_name(model);
        const std::string level = effort.empty() ? std::string(kUnknown) : effort;
        rows[name][level] += 1u;
        seen_levels.insert(level);
    };

    const std::uint32_t child_count = std::min(rec.child_count, total);
    const std::uint32_t parents = total - child_count;
    for (std::uint32_t i = 0; i < parents; ++i) {
        add_agent(parent_model, parent_effort);
    }
    for (std::uint32_t i = 0; i < child_count; ++i) {
        if (i < rec.children.size()) {
            add_agent(rec.children[i].model, rec.children[i].effort);
        } else {
            add_agent(std::string{}, std::string{});
        }
    }

    static const char* const kEffortOrder[] = {"none", "minimal", "low", "medium", "high", "xhigh", "max"};
    std::vector<std::string> columns;
    bool any_known = false;
    for (const std::string& lv : seen_levels) {
        if (lv != kUnknown) {
            any_known = true;
            break;
        }
    }
    if (any_known) {
        for (const char* std_lv : kEffortOrder) {
            if (seen_levels.count(std_lv) > 0) columns.emplace_back(std_lv);
        }
        for (const std::string& lv : seen_levels) {
            if (lv == kUnknown) continue;
            if (std::find(columns.begin(), columns.end(), lv) == columns.end()) {
                columns.push_back(lv);
            }
        }
        if (seen_levels.count(std::string(kUnknown)) > 0) {
            columns.emplace_back(kUnknown);
        }
    }

    struct RowOut {
        std::string name;
        std::uint32_t count = 0;
        const std::map<std::string, std::uint32_t>* levels = nullptr;
    };
    std::vector<RowOut> sorted;
    sorted.reserve(rows.size());
    for (const auto& kv : rows) {
        std::uint32_t sum = 0;
        for (const auto& lk : kv.second) sum += lk.second;
        sorted.push_back(RowOut{kv.first, sum, &kv.second});
    }
    std::sort(sorted.begin(), sorted.end(), [](const RowOut& a, const RowOut& b) {
        if (a.count != b.count) return a.count > b.count;
        return a.name < b.name;
    });

    std::string out = "| Model | Agents";
    for (const std::string& col : columns) {
        out += " | " + col;
    }
    out += " |\n|:--|:-:";
    for (std::size_t i = 0; i < columns.size(); ++i) {
        out += "|:-:";
    }
    out += "|";
    for (const RowOut& r : sorted) {
        out += "\n| " + r.name + " | " + std::to_string(r.count);
        for (const std::string& col : columns) {
            const auto it = r.levels->find(col);
            out += " | ";
            if (it != r.levels->end() && it->second > 0u) out += std::to_string(it->second);
        }
        out += " |";
    }
    out += "\n| **Total** | ==**" + std::to_string(total) + "**==";
    for (const std::string& col : columns) {
        std::uint32_t col_sum = 0;
        for (const RowOut& r : sorted) {
            const auto it = r.levels->find(col);
            if (it != r.levels->end()) col_sum += it->second;
        }
        out += " | ";
        if (col_sum > 0u) out += "**" + std::to_string(col_sum) + "**";
    }
    out += " |";
    return out;
}

std::string format_antigravity_usage(const sync::SessionMeter& meter) {
    int most_used = -1;
    for (const auto& window : meter.quota_windows) {
        if (window.remaining_percent >= 0 && window.remaining_percent <= 100)
            most_used = std::max(most_used, 100 - window.remaining_percent);
    }
    if (most_used < 0) return {};
    return "**Usage**\nUsage " + std::to_string(most_used) + "% used";
}

void SessionTranscript::commit_shown_streaming_chunk(bool cut) {
    if (streaming_text_.empty()) {
        if (!cut) next_chunk_continues_ = false;
        return;
    }
    const auto is_ascii_space = [](char c) noexcept {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r';
    };
    if (!cut && !next_chunk_continues_ &&
        std::all_of(streaming_text_.begin(), streaming_text_.end(), is_ascii_space)) {
        if (viewport_selection_ &&
            std::max(viewport_selection_->first, viewport_selection_->second).first == entries_.size()) {
            clear_viewport_selection();
        }
        streaming_text_.clear();
        stream_index_dirty_ = true;
        streaming_entry_id_ = 0;
        next_chunk_continues_ = false;
        return;
    }
    TranscriptEntry e;
    e.entry_id = streaming_entry_id_ != 0 ? streaming_entry_id_ : next_id_++;
    e.kind = TranscriptEntryKind::Ai;
    e.closed = true;
    e.continues = next_chunk_continues_;
    e.answer = false;
    e.from_person = false;
    e.text = std::move(streaming_text_);
    entries_.push_back(std::move(e));
    streaming_text_.clear();
    streaming_entry_id_ = 0;
    next_chunk_continues_ = cut && (open_turn_id_ != 0);
}

void SessionTranscript::begin_ai_turn(std::uint64_t turn_id) {
    if (turn_id == 0) turn_id = next_id_++;
    if (open_turn_id_ == turn_id) return;
    if (open_turn_id_ != 0) {
        commit_shown_streaming_chunk(false);
    }
    open_turn_id_ = turn_id;
    next_chunk_continues_ = false;
}

void SessionTranscript::append_streaming_ai(std::uint64_t turn_id, std::string_view delta) {
    if (open_turn_id_ != turn_id || open_turn_id_ == 0) {
        begin_ai_turn(turn_id);
    }
    if (delta.empty()) return;
    if (streaming_entry_id_ == 0) streaming_entry_id_ = next_id_++;
    streaming_text_.append(delta.data(), delta.size());
    note_new_content();
}

void SessionTranscript::append_person_message(std::string text) {
    commit_shown_streaming_chunk(open_turn_id_ != 0);
    TranscriptEntry e;
    e.entry_id = next_id_++;
    e.kind = TranscriptEntryKind::Person;
    e.closed = true;
    e.from_person = true;
    e.text = std::move(text);
    entries_.push_back(std::move(e));
    note_new_content();
}

void SessionTranscript::append_command_notice(std::string text,
                                              bool is_answer,
                                              std::string_view harness,
                                              const sync::SessionMeter* meter) {
    // R243: Any visible streaming AI chunk MUST be committed above BEFORE appending command output!
    commit_shown_streaming_chunk(open_turn_id_ != 0);

    // R244: Never emit "Antigravity does not report usage".
    if (harness == "antigravity" && text.find("Antigravity does not report usage") != std::string::npos) {
        text = format_antigravity_usage(meter != nullptr ? *meter : sync::SessionMeter{});
    }

    if (text.empty()) return;
    TranscriptEntry n;
    n.entry_id = next_id_++;
    n.kind = TranscriptEntryKind::Notice;
    n.closed = true;
    n.continues = false;
    n.answer = is_answer;
    n.from_person = false;
    n.text = std::move(text);
    entries_.push_back(std::move(n));
    note_new_content();
}

bool entry_asks_question(std::string_view reply) { return peer_question(reply); }

PeerShown peer_shown(const std::vector<TranscriptEntry>& transcript,
                     std::size_t i,
                     bool busy,
                     bool growing_peer) noexcept {
    if (i >= transcript.size()) return PeerShown::Hidden;
    const TranscriptEntry& e = transcript[i];
    if (e.kind != TranscriptEntryKind::Ai || !entry_asks_question(e.text)) return PeerShown::Hidden;
    if (i + 1 < transcript.size()) {
        return (transcript[i + 1].kind == TranscriptEntryKind::Bus || !transcript[i + 1].peer) ? PeerShown::Ask
                                                                                              : PeerShown::Hidden;
    }
    return (busy || growing_peer) ? PeerShown::Undecided : PeerShown::Ask;
}

bool HideModeConfig::hides_entry(const TranscriptEntry& e) const {
    if (e.kind == TranscriptEntryKind::Tool) {
        if (!show_tools) return true;
        for (const std::string& pfx : hidden_tool_prefixes) {
            if (!pfx.empty() && e.text.rfind(pfx, 0) == 0) return true;
        }
    }
    if (e.kind == TranscriptEntryKind::Notice && !show_notices) {
        return true;
    }
    if (!enabled) return false;
    if (e.answer || e.compaction || e.kind == TranscriptEntryKind::Ai || e.kind == TranscriptEntryKind::Person) {
        return false;
    }
    for (const TranscriptEntryKind k : kinds) {
        if (k == e.kind) return true;
    }
    if (e.kind == TranscriptEntryKind::Notice) {
        for (const std::string& frag : notice_fragments) {
            if (!frag.empty() && e.text.find(frag) != std::string::npos) return true;
        }
    }
    return false;
}

void SessionTranscript::end_ai_text_block(std::uint64_t turn_id) {
    if (open_turn_id_ == 0 || (turn_id != 0 && open_turn_id_ != turn_id)) return;
    commit_shown_streaming_chunk(false);
    next_chunk_continues_ = false;
}

void SessionTranscript::append_bus_message(std::string text, bool peer) {
    commit_shown_streaming_chunk(open_turn_id_ != 0);
    TranscriptEntry e;
    e.entry_id = next_id_++;
    e.kind = TranscriptEntryKind::Bus;
    e.closed = true;
    e.peer = peer;
    e.text = std::move(text);
    entries_.push_back(std::move(e));
}

void SessionTranscript::append_tool_line(std::string text, bool peer) {
    commit_shown_streaming_chunk(open_turn_id_ != 0);
    TranscriptEntry e;
    e.entry_id = next_id_++;
    e.kind = TranscriptEntryKind::Tool;
    e.closed = true;
    e.peer = peer;
    e.text = std::move(text);
    entries_.push_back(std::move(e));
}

void SessionTranscript::append_peer_ai(std::string text, bool continues) {
    commit_shown_streaming_chunk(open_turn_id_ != 0);
    TranscriptEntry e;
    e.entry_id = next_id_++;
    e.kind = TranscriptEntryKind::Ai;
    e.closed = true;
    e.continues = continues;
    e.peer = true;
    e.text = std::move(text);
    entries_.push_back(std::move(e));
    note_new_content();
}

void SessionTranscript::finish_ai_turn(std::uint64_t turn_id) {
    if (open_turn_id_ != 0 && (turn_id == 0 || open_turn_id_ == turn_id)) {
        commit_shown_streaming_chunk(false);
        open_turn_id_ = 0;
        next_chunk_continues_ = false;
    }
}

void SessionTranscript::clear() {
    preloaded_reply_images_.clear();
    poster_references_.clear();
    poster_layout_.clear();
    poster_layout_dirty_ = true;
    clear_viewport_selection();
    viewport_columns_ = 0;
    viewport_lines_.clear();
    viewport_projections_.clear();
    viewport_text_.clear();
    next_id_ = 1;
    open_turn_id_ = 0;
    streaming_entry_id_ = 0;
    next_chunk_continues_ = false;
    streaming_text_.clear();
    jump_to_latest();
    entries_.clear();
}

namespace {

bool same_viewport_filter(const HideModeConfig& a, const HideModeConfig& b) {
    return a.enabled == b.enabled && a.peer_talk == b.peer_talk &&
           a.kinds == b.kinds && a.notice_fragments == b.notice_fragments &&
           a.hidden_tool_prefixes == b.hidden_tool_prefixes &&
           a.show_tools == b.show_tools && a.show_notices == b.show_notices;
}

}  // namespace

void SessionTranscript::index_lines(std::size_t entry_index, std::string_view text, std::size_t columns,
                                    bool markdown, ScanProgress scan, ScanProgress* tail) const {
    auto& projection = viewport_projections_[entry_index];
    projection = scan.projection;
    // A previous rendering of the growing tail may have extended the last
    // wrapped row. Restore its boundary before reclassifying the tail.
    if (scan.join_cells) viewport_lines_.back().end = projection.size;
    for (;;) {
        const std::size_t start = scan.source;
        const auto newline = text.find('\n', start);
        const std::size_t end = newline == std::string_view::npos ? text.size() : newline;
        if (tail != nullptr && newline == std::string_view::npos) {
            // Appending may change parsing and wrapping of the last source line.
            *tail = {start, viewport_lines_.size(), viewport_text_.size(), scan.images, scan.fence_marker, scan.fence_length, projection, scan.join_cells, scan.join_crlf};
        }

        auto line = text.substr(start, end - start);
        const bool crlf = newline != std::string_view::npos && !line.empty() && line.back() == '\r';
        if (crlf) line.remove_suffix(1);
        const auto front = line.find_first_not_of(" \t");
        const auto content = front == std::string_view::npos ? std::string_view{} : line.substr(front);
        MarkdownFence state{scan.fence_marker, scan.fence_length};
        const bool fence = markdown && advance_markdown_fence(content, state);
        scan.fence_marker = state.marker;
        scan.fence_length = state.length;
        auto kind = state.length != 0 ? TranscriptBlockKind::CodeBlock : TranscriptBlockKind::Paragraph;
        std::string rendered;
        std::string poster_path;
        bool transformed = false;
        const auto marker = markdown && !fence && state.length == 0 ? ordered_list_marker_len(content) : 0;
        if (markdown && state.length == 0 && !fence && !content.empty() &&
            (marker != 0 || content[0] == '#' || content[0] == '>' || content.rfind("- ", 0) == 0 ||
             content.rfind("* ", 0) == 0 || content.rfind("![", 0) == 0 ||
             content.find_first_of("$`") != std::string_view::npos)) {
            auto block = parse_transcript_line(content, false, scan.images < ReplyImageCache::kMaxPerReply);
            kind = block.kind;
            if (kind == TranscriptBlockKind::ImagePoster) {
                ++scan.images;
                poster_path = std::move(block.image_path);
            }
            if (kind == TranscriptBlockKind::ListItem) rendered = marker ? content.substr(0, marker) : "• ";
            if (kind == TranscriptBlockKind::Quote) rendered = "│ ";
            const auto& block_text = block.rendered_text;
            if (kind == TranscriptBlockKind::ImagePoster || kind == TranscriptBlockKind::ImageFallback ||
                kind == TranscriptBlockKind::MathDisplay) {
                rendered += block_text;
            } else {
                std::size_t start_text = 0;
                for (const auto& span : inline_code_spans(block_text)) {
                    rendered.append(block_text, start_text, span.open - start_text);
                    rendered.append(block_text, span.open + span.length, span.close - span.open - span.length);
                    start_text = span.close + span.length;
                }
                rendered.append(block_text, start_text, block_text.size() - start_text);
            }
            transformed = rendered != line;
            line = rendered;
        } else if (kind == TranscriptBlockKind::CodeBlock && !fence && line.find('\t') != std::string_view::npos) {
            std::size_t column = 0;
            for (unsigned char byte : line) {
                if (byte == '\t') {
                    const auto spaces = 4 - column % 4;
                    rendered.append(spaces, ' ');
                    column += spaces;
                } else {
                    rendered += static_cast<char>(byte);
                    if ((byte & 0xc0u) != 0x80u) ++column;
                }
            }
            line = rendered;
            transformed = true;
        }

        const bool joinable = markdown && !fence && state.length == 0 && !content.empty() &&
            (kind == TranscriptBlockKind::Paragraph || kind == TranscriptBlockKind::Quote);
        if (joinable && (newline != std::string_view::npos || scan.join_cells)) {
            const auto first = line.find_first_not_of(" \t\r");
            if (first != std::string_view::npos)
                line = line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
        }
        const bool join = scan.join_cells && joinable && viewport_lines_.back().kind == kind;
        if (scan.join_cells && !join) {
            if (scan.join_crlf) viewport_text_ += '\r';
            viewport_text_ += '\n';
            projection.size = viewport_text_.size() - projection.begin;
        }
        if (!projection.active && (fence || transformed || (joinable && newline != std::string_view::npos))) {
            // Before the first transformed line, source and display offsets agree.
            projection = {viewport_text_.size(), start, true};
            viewport_text_.append(text.substr(0, start));
        }
        std::size_t cells = 0;
        std::size_t resume = 0;
        if (join) {
            // Reuse the previous wrapped row without rescanning the paragraph.
            // The separator is deferred until we know the next line's kind.
            resume = viewport_lines_.back().begin;
            cells = scan.join_cells;
            viewport_lines_.pop_back();
            constexpr std::string_view quote = "│ ";
            if (kind == TranscriptBlockKind::Quote && line.rfind(quote, 0) == 0)
                line.remove_prefix(quote.size());
            if (cells == columns) {
                viewport_lines_.push_back({entry_index, resume, projection.size, kind});
                resume = projection.size;
                cells = 0;
            }
            viewport_text_ += ' ';
            ++projection.size;
            ++cells;
        }
        scan.join_cells = 0;
        if (!fence) {
            const auto offset = projection.active ? projection.size : start;
            std::size_t begin = join ? resume : offset;
            for (std::size_t i = 0; i < line.size(); ++i) {
                if ((static_cast<unsigned char>(line[i]) & 0xc0u) == 0x80u) continue;
                if (cells == columns) {
                    viewport_lines_.push_back({entry_index, begin, offset + i, kind});
                    begin = offset + i;
                    cells = 0;
                }
                ++cells;
            }
            viewport_lines_.push_back({entry_index, begin, offset + line.size(), kind});
            if (!poster_path.empty()) {
                poster_references_.push_back({viewport_lines_.size() - 1, std::move(poster_path)});
            }
            if (projection.active) {
                viewport_text_.append(line);
                if (joinable && cells && newline != std::string_view::npos) {
                    scan.join_cells = cells;
                    scan.join_crlf = crlf;
                } else {
                    if (crlf) viewport_text_ += '\r';
                    if (newline != std::string_view::npos) viewport_text_ += '\n';
                }
                projection.size = viewport_text_.size() - projection.begin;
            }
        }

        if (newline == std::string_view::npos) return;
        scan.source = end + 1;
    }
}

void SessionTranscript::set_scroll_y(float y) noexcept {
    if (!std::isfinite(y)) return;
    scroll_y_ = std::max(0.0f, y);
    following_latest_ = false;
}

void SessionTranscript::scroll_to(float y, float max_y) noexcept {
    if (!std::isfinite(y) || !std::isfinite(max_y) || max_y < 0.0f) return;
    if (y >= max_y) {
        jump_to_latest();
    } else {
        set_scroll_y(y);
    }
}

void SessionTranscript::jump_to_latest() noexcept {
    scroll_y_ = 0.0f;
    following_latest_ = true;
    unread_tail_ = false;
}

namespace {
std::size_t display_cells(std::string_view text) {
    return static_cast<std::size_t>(std::count_if(text.begin(), text.end(), [](unsigned char byte) {
        return (byte & 0xc0u) != 0x80u;
    }));
}

std::size_t balance_start(std::string_view row) {
    constexpr std::string_view suffix = "% used";
    if (row.size() <= suffix.size() || row.substr(row.size() - suffix.size()) != suffix)
        return std::string_view::npos;
    const auto prefix = row.substr(0, row.size() - suffix.size());
    const auto space = prefix.rfind(' ');
    if (!space || space == std::string_view::npos || space + 1 == prefix.size() ||
        prefix.find_first_not_of("0123456789", space + 1) != std::string_view::npos)
        return std::string_view::npos;
    return space + 1;
}
}  // namespace

bool SessionTranscript::preload_reply_image(std::string path, const std::vector<std::uint8_t>& bytes) {
    if (path.empty() || path.find(char{0}) != std::string::npos ||
        (path.front() != '/' && !(path.size() > 2 && path[1] == ':' &&
                                  (path[2] == '/' || path[2] == '\\')))) return false;
    if (bytes.size() > 10u * 1024u * 1024u) return false;
    const auto header = inspect_image_header(bytes);
    if (header.format == ImageFormat::Unknown || !header.width_px || !header.height_px ||
        header.width_px > 8192u || header.height_px > 8192u ||
        std::uint64_t{header.width_px} * header.height_px > 32u * 1024u * 1024u) return false;
    if (preloaded_reply_images_.size() == ReplyImageCache::kMaxSlots &&
        preloaded_reply_images_.find(path) == preloaded_reply_images_.end()) return false;
    preloaded_reply_images_.insert_or_assign(std::move(path), header);
    poster_layout_dirty_ = true;
    return true;
}

void SessionTranscript::set_reply_image_column_fraction(float fraction) noexcept {
    if (reply_image_column_fraction_ != fraction && fraction > 0.0f && fraction <= 1.0f) {
        reply_image_column_fraction_ = fraction;
        poster_layout_dirty_ = true;
    }
}

void SessionTranscript::layout_posters(float width) const {
    poster_layout_.clear();
    double extra = 0.0;
    if (!preloaded_reply_images_.empty()) {
        for (const auto& reference : poster_references_) {
            const auto found = preloaded_reply_images_.find(reference.path);
            if (found == preloaded_reply_images_.end()) continue;
            const auto& header = found->second;
            const auto [w, h] = fit_image_poster_bounds(header.width_px, header.height_px,
                                                        width * reply_image_column_fraction_, 1.0f, 1.0f);
            if (w < 1.0f || h < 1.0f) continue;
            const auto bottom = (static_cast<double>(reference.line) + 1.0) * kViewportLineHeight + extra + h;
            poster_layout_.push_back({reference.line, w, h, extra, bottom});
            extra += h;
        }
    }
    poster_layout_width_ = width;
    poster_layout_dirty_ = false;
}

double SessionTranscript::viewport_row_top(std::size_t line) const noexcept {
    const auto next = std::lower_bound(poster_layout_.begin(), poster_layout_.end(), line,
        [](const PosterLayout& poster, std::size_t row) { return poster.line < row; });
    const double extra = next != poster_layout_.end() ? next->extra_before :
                         (poster_layout_.empty() ? 0.0 :
                          poster_layout_.back().extra_before + poster_layout_.back().height);
    return static_cast<double>(line) * kViewportLineHeight + extra;
}

std::size_t SessionTranscript::viewport_row_at(double y) const noexcept {
    if (y <= 0.0) return 0;
    const auto poster = std::upper_bound(poster_layout_.begin(), poster_layout_.end(), y,
        [](double offset, const PosterLayout& item) { return offset < item.bottom; });
    if (poster != poster_layout_.end() && y >= poster->bottom - poster->height - kViewportLineHeight)
        return poster->line;
    const double extra = poster != poster_layout_.end() ? poster->extra_before :
                         (poster_layout_.empty() ? 0.0 :
                          poster_layout_.back().extra_before + poster_layout_.back().height);
    return static_cast<std::size_t>(std::clamp(std::floor((y - extra) / kViewportLineHeight), 0.0,
                                               static_cast<double>(viewport_lines_.size())));
}

float SessionTranscript::viewport_line_top(std::size_t line) const noexcept {
    return static_cast<float>(viewport_row_top(line));
}

std::size_t SessionTranscript::viewport_line_at(double content_y) const noexcept {
    if (viewport_lines_.empty() || std::isnan(content_y)) return 0;
    return std::min(viewport_row_at(content_y), viewport_lines_.size() - 1);
}

std::pair<float, float> SessionTranscript::viewport_poster_size(std::size_t line) const noexcept {
    const auto poster = std::lower_bound(poster_layout_.begin(), poster_layout_.end(), line,
        [](const PosterLayout& item, std::size_t row) { return item.line < row; });
    if (poster == poster_layout_.end() || poster->line != line) return {};
    return {poster->width, poster->height};
}

TranscriptViewport SessionTranscript::viewport(const HideModeConfig& cfg, float width, float height) const {
    if (!std::isfinite(width) || !std::isfinite(height) || width <= 0.0f || height <= 0.0f) {
        return {};
    }
    const auto columns = static_cast<std::size_t>(std::clamp(width / kViewportCellWidth, 1.0f, 65536.0f));
    const bool folds = cfg.enabled && cfg.peer_talk == PeerTalkMode::Fold;
    const bool open_turn = has_open_turn();
    const bool entries_changed = indexed_entries_ != entries_.size();
    const bool filter_changed = !same_viewport_filter(cfg, viewport_config_);
    const bool reset = viewport_columns_ != columns || filter_changed ||
                       (folds && (entries_changed || indexed_open_turn_ != open_turn));
    const bool poster_geometry_changed = poster_layout_dirty_ ||
        (width != poster_layout_width_ && !preloaded_reply_images_.empty());
    std::optional<IndexedLine> anchor;
    double anchor_offset = 0.0;
    if ((filter_changed || poster_geometry_changed) && !following_latest_ &&
        viewport_columns_ != 0 && !viewport_lines_.empty()) {
        const auto old_line = viewport_line_at(scroll_y_);
        anchor = viewport_lines_[old_line];
        anchor_offset = scroll_y_ - viewport_row_top(old_line);
    }
    // A growing number can become a list marker. Its preceding soft space
    // then becomes a two-byte CRLF, shifting selection offsets in that tail.
    const auto old_stream = viewport_projections_.empty() ? 0 : viewport_projections_.size() - 1;
    const auto boundary = stream_tail_.projection.size;
    const bool track_break = viewport_selection_ && indexed_stream_size_ != 0 &&
        stream_tail_.join_cells && stream_tail_.join_crlf &&
        stream_tail_.projected_bytes < viewport_text_.size() &&
        viewport_text_[stream_tail_.projected_bytes] == ' ';
    if (reset) {
        viewport_config_ = cfg;
        viewport_columns_ = columns;
        indexed_entries_ = 0;
        committed_lines_ = 0;
        committed_text_ = 0;
    }
    if (reset || entries_changed || stream_index_dirty_ || indexed_stream_size_ != streaming_text_.size()) {
        ++viewport_revision_;
        viewport_projections_.resize(entries_.size() + 1);
        ScanProgress stream_start{};
        if (!reset && !entries_changed && !stream_index_dirty_ &&
            indexed_stream_size_ != 0 && indexed_stream_size_ < streaming_text_.size()) {
            stream_start = stream_tail_;
            viewport_lines_.resize(stream_start.rows);
            viewport_text_.resize(stream_start.projected_bytes);
        } else {
            viewport_lines_.resize(committed_lines_);
            viewport_text_.resize(committed_text_);
        }
        const auto first_discarded = std::lower_bound(poster_references_.begin(), poster_references_.end(),
            viewport_lines_.size(),
            [](const PosterReference& ref, std::size_t row) { return ref.line < row; });
        poster_references_.erase(first_discarded, poster_references_.end());
        poster_layout_dirty_ = true;
        for (std::size_t i = indexed_entries_; i < entries_.size(); ++i) {
            const TranscriptEntry& entry = entries_[i];
            if (folds && entry.peer) {
                const auto shown = peer_shown(entries_, i, open_turn, false);
                if (shown == PeerShown::Undecided) break;
                if (shown == PeerShown::Hidden) continue;
            } else if (cfg.hides_entry(entry)) {
                continue;
            }
            // The usage title is a wire marker. Copy and Find must see the
            // same rows as the viewport, while the saved notice stays intact.
            constexpr std::string_view marker = "**Usage**\n";
            std::string_view text = entry.text;
            ScanProgress start{};
            if (entry.kind == TranscriptEntryKind::Notice && text.rfind(marker, 0) == 0 &&
                text.size() > marker.size() && text.substr(text.size() - 6) == "% used") {
                text.remove_prefix(marker.size());
                start.projection = {viewport_text_.size(), 0, true};
            }
            const auto first_row = viewport_lines_.size();
            index_lines(i, text, columns, entry.kind == TranscriptEntryKind::Ai && !entry.from_person,
                        start, nullptr);
            if (start.projection.active && viewport_lines_.size() > first_row + 1) {
                // Keep ordinary wrapping if the complete grid cannot fit.
                std::size_t labels = 0, balances = 0;
                bool valid = true;
                for (auto r = first_row; r < viewport_lines_.size(); ++r) {
                    const auto row = viewport_line(r);
                    const auto split = balance_start(row);
                    if (split == std::string_view::npos) { valid = false; break; }
                    labels = std::max(labels, display_cells(row.substr(0, split)));
                    balances = std::max(balances, row.size() - split);
                }
                if (valid && labels + balances <= columns) {
                    for (auto r = first_row; r < viewport_lines_.size(); ++r)
                        viewport_lines_[r].balance_edge = static_cast<std::uint32_t>(labels + balances);
                }
            }
        }
        indexed_entries_ = entries_.size();
        if (reset || entries_changed) {
            committed_lines_ = viewport_lines_.size();
            committed_text_ = viewport_text_.size();
        }
        indexed_stream_size_ = streaming_text_.size();
        stream_index_dirty_ = false;
        if (!streaming_text_.empty()) {
            index_lines(entries_.size(), streaming_text_, columns, true, stream_start, &stream_tail_);
        }
        if (track_break && old_stream < viewport_projections_.size() &&
            viewport_entry_text(old_stream).size() >= boundary + 2 &&
            viewport_entry_text(old_stream).substr(boundary, 2) == "\r\n") {
            for (auto* point : {&viewport_selection_->first, &viewport_selection_->second}) {
                if (point->first == old_stream && point->second > boundary) ++point->second;
            }
        }
    }
    indexed_open_turn_ = open_turn;
    if (poster_layout_dirty_ || width != poster_layout_width_) layout_posters(width);
    const auto count = viewport_lines_.size();
    const double max_scroll = std::max(0.0, viewport_row_top(count) - height);
    if (anchor) {
        const auto line = std::lower_bound(viewport_lines_.begin(), viewport_lines_.end(), *anchor,
            [](const IndexedLine& candidate, const IndexedLine& prior) {
                return candidate.entry_index < prior.entry_index ||
                       (candidate.entry_index == prior.entry_index && candidate.end <= prior.begin &&
                        candidate.begin != prior.begin);
            });
        if (line == viewport_lines_.end()) {
            scroll_y_ = static_cast<float>(max_scroll);
        } else {
            const auto row = static_cast<std::size_t>(line - viewport_lines_.begin());
            const double top = viewport_row_top(row);
            const auto last_offset = std::nextafter(viewport_row_top(row + 1) - top, 0.0);
            const double into = line->entry_index == anchor->entry_index ?
                                std::clamp(anchor_offset, 0.0, last_offset) : 0.0;
            scroll_y_ = static_cast<float>(std::min(top + into, max_scroll));
        }
    }
    const double y = following_latest_ ? max_scroll : std::clamp<double>(scroll_y_, 0.0, max_scroll);
    const auto first = viewport_row_at(y);
    const auto end = std::min(count, viewport_row_at(std::nextafter(y + height, y)) + 1);
    return {first, end, count, static_cast<float>(y), static_cast<float>(max_scroll)};
}

std::string_view SessionTranscript::viewport_line(std::size_t line) const noexcept {
    if (line >= viewport_lines_.size()) return {};
    const IndexedLine& indexed = viewport_lines_[line];
    if (indexed.entry_index > entries_.size()) return {};
    const auto text = viewport_entry_text(indexed.entry_index);
    if (indexed.end > text.size()) return {};
    return text.substr(indexed.begin, indexed.end - indexed.begin);
}

TranscriptBlockKind SessionTranscript::viewport_line_kind(std::size_t line) const noexcept {
    return line < viewport_lines_.size() ? viewport_lines_[line].kind : TranscriptBlockKind::Paragraph;
}

std::string_view SessionTranscript::viewport_entry_text(std::size_t index) const noexcept {
    const auto& projection = viewport_projections_[index];
    if (projection.active) return std::string_view(viewport_text_).substr(projection.begin, projection.size);
    return index == entries_.size() ? streaming_text_ : entries_[index].text;
}

std::pair<std::uint64_t, std::string_view> SessionTranscript::viewport_entry(
        std::size_t entry_index) const noexcept {
    const auto first = std::lower_bound(viewport_lines_.begin(), viewport_lines_.end(), entry_index,
                                        [](const IndexedLine& row, std::size_t i) { return row.entry_index < i; });
    if (first == viewport_lines_.end() || first->entry_index != entry_index) return {};
    const auto id = entry_index == entries_.size() ? streaming_entry_id_ : entries_[entry_index].entry_id;
    return {id, viewport_entry_text(entry_index)};
}

TranscriptLineRange SessionTranscript::viewport_line_range(std::size_t line) const noexcept {
    if (line >= viewport_lines_.size()) return {};
    const auto& row = viewport_lines_[line];
    const auto id = row.entry_index == entries_.size() ? streaming_entry_id_ : entries_[row.entry_index].entry_id;
    return {id, row.begin, row.end};
}

void SessionTranscript::reveal_viewport_match(std::uint64_t entry_id, std::size_t offset,
                                             const TranscriptViewport& viewport, float height) {
    const auto entry = std::lower_bound(entries_.begin(), entries_.end(), entry_id,
                                        [](const TranscriptEntry& e, std::uint64_t id) { return e.entry_id < id; });
    if (entry == entries_.end() ? entry_id != streaming_entry_id_ : entry->entry_id != entry_id) return;
    const auto i = static_cast<std::size_t>(entry - entries_.begin());
    const auto top = std::lower_bound(viewport_lines_.begin(), viewport_lines_.end(), i,
                                      [](const IndexedLine& row, std::size_t index) { return row.entry_index < index; });
    const auto line = std::lower_bound(top, viewport_lines_.end(), offset,
                                      [i](const IndexedLine& row, std::size_t byte) {
                                          return row.entry_index == i && row.end <= byte;
                                      });
    if (line == viewport_lines_.end() || line->entry_index != i) return;
    const auto line_y = viewport_line_top(static_cast<std::size_t>(line - viewport_lines_.begin()));
    if (line_y < viewport.scroll_y || line_y + kViewportLineHeight > viewport.scroll_y + height) {
        const auto top_y = viewport_line_top(static_cast<std::size_t>(top - viewport_lines_.begin()));
        set_scroll_y(std::clamp(top_y - height / 3.0f, line_y + kViewportLineHeight - std::max(height, kViewportLineHeight), line_y));
    }
}

SessionTranscript::BalanceLayout SessionTranscript::viewport_balance(std::size_t line) const noexcept {
    if (line >= viewport_lines_.size() || !viewport_lines_[line].balance_edge) return {};
    const auto text = viewport_line(line);
    const auto split = balance_start(text);
    if (split == std::string_view::npos) return {};
    const auto edge = viewport_lines_[line].balance_edge;
    const auto width = display_cells(text);
    if (width > edge) return {};
    return {split, edge - (text.size() - split), edge - width};
}

float SessionTranscript::viewport_cell_at(std::size_t line, std::size_t byte) const noexcept {
    const auto layout = viewport_balance(line);
    return static_cast<float>(display_cells(viewport_line(line).substr(0, byte)) +
                              (byte >= layout.byte ? layout.padding : 0));
}

std::optional<SessionTranscript::SelectionPoint> SessionTranscript::viewport_selection_point(
    std::size_t line, float x) const noexcept {
    if (line >= viewport_lines_.size() || std::isnan(x)) return std::nullopt;
    const auto& indexed = viewport_lines_[line];
    const std::string_view text = viewport_line(line);
    float cells = std::floor(std::max(0.0f, x) / kViewportCellWidth + 0.5f);
    const auto layout = viewport_balance(line);
    if (layout.padding && cells >= static_cast<float>(layout.column - layout.padding))
        cells = std::max(cells, static_cast<float>(layout.column)) - static_cast<float>(layout.padding);
    std::size_t byte = 0;
    while (byte < text.size() && cells >= 1.0f) {
        ++byte;
        while (byte < text.size() && (static_cast<unsigned char>(text[byte]) & 0xc0u) == 0x80u) ++byte;
        cells -= 1.0f;
    }
    return SelectionPoint{indexed.entry_index, indexed.begin + byte};
}

bool SessionTranscript::begin_viewport_selection(std::size_t line, float x) noexcept {
    const auto point = viewport_selection_point(line, x);
    if (!point) return false;
    viewport_selection_.emplace(*point, *point);
    return true;
}

void SessionTranscript::extend_viewport_selection(std::size_t line, float x) noexcept {
    if (!viewport_selection_) return;
    if (const auto point = viewport_selection_point(line, x)) viewport_selection_->second = *point;
}

bool SessionTranscript::has_viewport_selection() const noexcept {
    return viewport_selection_ && viewport_selection_->first != viewport_selection_->second;
}

std::pair<float, float> SessionTranscript::viewport_selection_cells(std::size_t line) const noexcept {
    if (!has_viewport_selection() || line >= viewport_lines_.size()) return {};
    const auto& row = viewport_lines_[line];
    const auto [first, last] = std::minmax(viewport_selection_->first, viewport_selection_->second);
    const auto from = std::max(first, SelectionPoint{row.entry_index, row.begin});
    const auto to = std::min(last, SelectionPoint{row.entry_index, row.end});
    if (from >= to) return {};
    return {viewport_cell_at(line, from.second - row.begin), viewport_cell_at(line, to.second - row.begin)};
}

ClipboardBundle SessionTranscript::copy_viewport_selection() const {
    if (!has_viewport_selection()) return {};
    const auto [first, last] = std::minmax(viewport_selection_->first, viewport_selection_->second);
    const auto find_entry = [&](std::size_t entry_index) {
        return std::lower_bound(viewport_lines_.begin(), viewport_lines_.end(), entry_index,
                               [](const IndexedLine& line, std::size_t index) { return line.entry_index < index; });
    };
    auto row = find_entry(first.first);
    const auto end = find_entry(last.first);
    if (row == viewport_lines_.end() || row->entry_index != first.first ||
        end == viewport_lines_.end() || end->entry_index != last.first || last.first > entries_.size()) {
        return {};
    }

    ClipboardBundle bundle;
    for (;;) {
        const auto index = row->entry_index;
        const auto text = viewport_entry_text(index);
        const auto start = index == first.first ? first.second : 0;
        const auto length = index == last.first ? last.second - start : text.size() - start;
        if (start > text.size() || length > text.size() - start) return {};
        bundle.plain_text.append(text.substr(start, length));
        if (index == last.first) break;
        bundle.plain_text += '\n';
        row = find_entry(index + 1);
    }
    bundle.has_content = !bundle.plain_text.empty();
    return bundle;
}

void SessionTranscript::adopt_synced_content(SessionTranscript&& next) {
    // Replayed snapshots share their closed prefix with the current transcript.
    // Existing line ranges remain usable as long as each indexed entry still matches.
    const auto same_entry = [](const TranscriptEntry& a, const TranscriptEntry& b) {
        return a.entry_id == b.entry_id && a.kind == b.kind && a.closed == b.closed &&
               a.continues == b.continues && a.answer == b.answer && a.from_person == b.from_person &&
               a.peer == b.peer && a.compaction == b.compaction && a.text == b.text;
    };
    if (viewport_columns_ != 0 &&
        (indexed_entries_ > next.entries_.size() ||
         !std::equal(entries_.begin(), entries_.begin() + indexed_entries_, next.entries_.begin(), same_entry))) {
        clear_viewport_selection();
        viewport_columns_ = 0;
        viewport_lines_.clear();
        viewport_projections_.clear();
        viewport_text_.clear();
    }
    if (next.streaming_text_.compare(0, streaming_text_.size(), streaming_text_) != 0) {
        // A snapshot may seal the old streaming row. Keep its endpoint if
        // the new committed entry still contains the selected bytes.
        const std::string_view replacement = entries_.size() < next.entries_.size()
                                                ? next.entries_[entries_.size()].text
                                                : next.streaming_text_;
        if (viewport_selection_ &&
            std::max(viewport_selection_->first, viewport_selection_->second).first == entries_.size() &&
            replacement.substr(0, streaming_text_.size()) != streaming_text_) {
            clear_viewport_selection();
        }
        stream_index_dirty_ = true;
    }
    // Sealing the already visible stream does not introduce unread content.
    // A replacement that grows the stream or adds another row does.
    const std::size_t added = next.entries_.size() > entries_.size()
                                  ? next.entries_.size() - entries_.size()
                                  : 0;
    if (!following_latest_) {
        const bool stream_sealed = added > 0 && !streaming_text_.empty() &&
                                   next.entries_[entries_.size()].entry_id == streaming_entry_id_ &&
                                   next.entries_[entries_.size()].kind == TranscriptEntryKind::Ai &&
                                   next.entries_[entries_.size()].text == streaming_text_;
        if (added > (stream_sealed ? 1u : 0u) ||
            (!next.streaming_text_.empty() &&
             (next.streaming_entry_id_ != streaming_entry_id_ || next.streaming_text_ != streaming_text_))) {
            note_new_content();
        }
    }
    next_id_ = next.next_id_;
    open_turn_id_ = next.open_turn_id_;
    streaming_entry_id_ = next.streaming_entry_id_;
    next_chunk_continues_ = next.next_chunk_continues_;
    streaming_text_ = std::move(next.streaming_text_);
    entries_ = std::move(next.entries_);
}

std::vector<TranscriptEntry> SessionTranscript::rendered_entries() const {
    std::vector<TranscriptEntry> out = entries_;
    if (!streaming_text_.empty()) {
        TranscriptEntry tail;
        tail.entry_id = streaming_entry_id_ != 0 ? streaming_entry_id_ : next_id_;
        tail.kind = TranscriptEntryKind::Ai;
        tail.closed = false;
        tail.continues = next_chunk_continues_;
        tail.answer = false;
        tail.from_person = false;
        tail.text = streaming_text_;
        out.push_back(std::move(tail));
    }
    return out;
}

std::vector<TranscriptEntry> SessionTranscript::visible_entries(const HideModeConfig& cfg,
                                                                bool busy,
                                                                bool growing_peer,
                                                                bool* out_growing_visible) const {
    const bool folds = cfg.enabled && cfg.peer_talk == PeerTalkMode::Fold;
    std::vector<TranscriptEntry> out;
    out.reserve(entries_.size() + 1);
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const TranscriptEntry& e = entries_[i];
        if (folds && e.peer) {
            const PeerShown shown = peer_shown(entries_, i, busy, growing_peer);
            if (shown == PeerShown::Undecided) {
                break;
            }
            if (shown == PeerShown::Hidden) {
                continue;
            }
        } else if (cfg.hides_entry(e)) {
            continue;
        }
        out.push_back(e);
    }
    const bool show_growing = !streaming_text_.empty() && !(folds && growing_peer);
    if (out_growing_visible != nullptr) {
        *out_growing_visible = show_growing;
    }
    if (show_growing) {
        TranscriptEntry tail;
        tail.entry_id = streaming_entry_id_ != 0 ? streaming_entry_id_ : next_id_;
        tail.kind = TranscriptEntryKind::Ai;
        tail.closed = false;
        tail.continues = next_chunk_continues_;
        tail.peer = growing_peer;
        tail.text = streaming_text_;
        out.push_back(std::move(tail));
    }
    return out;
}

TranscriptModeLayout SessionTranscript::layout_visible_items(
    const HideModeConfig& cfg,
    float column_width,
    const TranscriptSpacingStyle& spacing,
    bool busy,
    bool growing_peer,
    const std::function<float(const TranscriptEntry&, float)>& measure_fn,
    const TranscriptModeLayout* known_other_mode) const {
    TranscriptModeLayout layout;
    layout.width = column_width;
    layout.hide_mode = cfg.enabled;

    bool growing_visible = false;
    const std::vector<TranscriptEntry> vis = visible_entries(cfg, busy, growing_peer, &growing_visible);
    layout.items.reserve(vis.size());
    for (std::size_t i = 0; i < vis.size(); ++i) {
        const TranscriptEntry& e = vis[i];
        TranscriptLayoutItem item;
        item.entry_id = e.entry_id;
        item.kind = e.kind;
        item.entry_count = 1;
        item.piece_count = 1;
        // R258 (bf4c8464): adjacent visible AI entries (and a visible growing AI tail after a visible AI entry)
        // continue as one reply (`line_pitch` gap) in BOTH hide mode on and off!
        item.continues_reply = (e.kind == TranscriptEntryKind::Ai && i > 0 &&
                                vis[i - 1].kind == TranscriptEntryKind::Ai);
        item.growing = !e.closed && e.kind == TranscriptEntryKind::Ai;
        item.gap_above = (i == 0) ? 0.0f : (item.continues_reply ? spacing.line_pitch : spacing.entry_gap);
        if (measure_fn) {
            item.height = std::max(0.0f, measure_fn(e, column_width));
        }
        item.text = e.text;
        layout.items.push_back(std::move(item));
    }

    // Backfill unmeasured single-entry non-tool item heights from heights measured in the other mode,
    // adjusting for `continues_reply` gap differences when widths match within 1 px.
    if (known_other_mode != nullptr &&
        (layout.width < 1.0f || known_other_mode->width < 1.0f ||
         std::abs(layout.width - known_other_mode->width) < 1.0f)) {
        const float shorter = std::max(0.0f, spacing.entry_gap - spacing.line_pitch);
        const auto& known = known_other_mode->items;
        for (std::size_t m = 0; m < layout.items.size(); ++m) {
            TranscriptLayoutItem& item = layout.items[m];
            if (item.height > 0.0f || item.entry_count != 1 || item.piece_count != 1 ||
                item.kind == TranscriptEntryKind::Tool) {
                continue;
            }
            const auto at = std::lower_bound(
                known.begin(), known.end(), item.entry_id,
                [](const TranscriptLayoutItem& lhs, std::uint64_t id) { return lhs.entry_id < id; });
            if (at != known.end() && at->entry_id == item.entry_id &&
                at->entry_count == 1 && at->piece_count == 1 && at->height > 0.0f) {
                const auto j = static_cast<std::size_t>(at - known.begin());
                const bool known_short = (j + 1 < known.size() && known[j + 1].continues_reply);
                const bool item_short = (m + 1 < layout.items.size() && layout.items[m + 1].continues_reply);
                item.height = std::max(at->height + (known_short ? shorter : 0.0f) - (item_short ? shorter : 0.0f), 0.0f);
            }
        }
    }

    float y = 0.0f;
    for (std::size_t i = 0; i < layout.items.size(); ++i) {
        if (i > 0) y += layout.items[i].gap_above;
        layout.items[i].top = y;
        y += layout.items[i].height;
        layout.items[i].bottom = y;
    }
    layout.total_height = y;
    return layout;
}

float SessionTranscript::anchor_scroll_for_hide_toggle(const TranscriptModeLayout& prev_layout,
                                                       const TranscriptModeLayout& next_layout,
                                                       float scroll_y,
                                                       float viewport_h,
                                                       bool pinned_to_bottom) noexcept {
    const float next_max = std::max(0.0f, next_layout.total_height - std::max(0.0f, viewport_h));
    if (pinned_to_bottom || next_layout.items.empty()) {
        return next_max;
    }
    // Layout items have nondecreasing bottoms and retain transcript entry order.
    const auto anchor = std::upper_bound(
        prev_layout.items.begin(), prev_layout.items.end(), scroll_y,
        [](float y, const TranscriptLayoutItem& item) { return y < item.bottom; });
    if (anchor == prev_layout.items.end()) return next_max;
    const auto target = std::lower_bound(
        next_layout.items.begin(), next_layout.items.end(), anchor->entry_id,
        [](const TranscriptLayoutItem& item, std::uint64_t id) { return item.entry_id < id; });
    if (target == next_layout.items.end()) return next_max;

    float y = target->top;
    if (target->entry_id == anchor->entry_id) {
        const float into = scroll_y - anchor->top;
        const float height = target->bottom - target->top;
        // Preserve the exact offset, including an unchanged gap. If the row
        // shrank past it, keep the anchor within the surviving row.
        y += into < height ? into : std::max(0.0f, height - 1.0f);
    }
    return std::clamp(y, 0.0f, next_max);
}

TranscriptHandoverState SessionTranscript::export_handover() const {
    TranscriptHandoverState st;
    st.next_id = next_id_;
    st.open_turn_id = open_turn_id_;
    st.streaming_entry_id = streaming_entry_id_;
    st.next_chunk_continues = next_chunk_continues_;
    st.streaming_text = streaming_text_;
    st.scroll_y = scroll_y_;
    st.entries = entries_;
    st.following_latest = following_latest_;
    st.unread_tail = unread_tail_;
    return st;
}

void SessionTranscript::restore_handover(const TranscriptHandoverState& st) {
    preloaded_reply_images_.clear();
    poster_references_.clear();
    poster_layout_.clear();
    poster_layout_dirty_ = true;
    clear_viewport_selection();
    viewport_columns_ = 0;
    viewport_lines_.clear();
    viewport_projections_.clear();
    viewport_text_.clear();
    next_id_ = std::max<std::uint64_t>(1, st.next_id);
    open_turn_id_ = st.open_turn_id;
    streaming_entry_id_ = st.streaming_entry_id;
    next_chunk_continues_ = st.next_chunk_continues;
    streaming_text_ = st.streaming_text;
    scroll_y_ = std::isfinite(st.scroll_y) ? std::max(0.0f, st.scroll_y) : 0.0f;
    following_latest_ = st.following_latest;
    unread_tail_ = st.unread_tail && !following_latest_;
    entries_ = st.entries;
}

std::vector<TranscriptBlock> SessionTranscript::rendered_blocks() const {
    const std::vector<TranscriptEntry> list = rendered_entries();
    std::vector<TranscriptBlock> out;
    std::size_t idx = 0;
    for (const TranscriptEntry& e : list) {
        std::vector<TranscriptBlock> parsed =
            parse_transcript_markdown(e.entry_id, e.text, e.from_person, !e.closed, session_id_);
        if (parsed.empty() && e.kind == TranscriptEntryKind::Notice) {
            TranscriptBlock nb;
            nb.entry_id = e.entry_id;
            nb.block_index = idx++;
            nb.kind = TranscriptBlockKind::Notice;
            nb.from_person = false;
            nb.queued_or_held = false;
            nb.raw_markdown = e.text;
            nb.rendered_text = e.text;
            out.push_back(std::move(nb));
            continue;
        }
        for (TranscriptBlock& b : parsed) {
            if (e.kind == TranscriptEntryKind::Notice && b.kind == TranscriptBlockKind::Paragraph) {
                b.kind = TranscriptBlockKind::Notice;
            }
            b.block_index = idx++;
            out.push_back(std::move(b));
        }
    }
    return out;
}

KnightRiderLayout compute_knight_rider_layout(std::uint32_t requested_agents,
                                              float row_width_pt,
                                              float cell_width_pt,
                                              float gap_pt,
                                              float share_percent,
                                              float badge_width_pt,
                                              float person_max_percent) noexcept {
    KnightRiderLayout lay;
    lay.requested_agents = std::clamp<std::uint32_t>(requested_agents, 1u, kMaxActiveAgents);
    const float cw = std::max(1.0f, cell_width_pt);
    const float gp = std::max(0.0f, gap_pt);
    const float pitch = cw + gp;
    const auto fits_in = [&](float width) noexcept -> std::uint32_t {
        const float fits = pitch > 0.0f
                               ? std::floor((std::max(0.0f, width) + gp + 0.01f) / pitch)
                               : static_cast<float>(lay.requested_agents);
        const auto capped = static_cast<std::uint32_t>(std::min(fits, static_cast<float>(kMaxActiveAgents)));
        return std::clamp<std::uint32_t>(capped, 1u, lay.requested_agents);
    };
    if (row_width_pt > 0.0f) {
        const float share = std::clamp(share_percent, 1.0f, 100.0f) / 100.0f;
        const float beside = std::clamp(100.0f - person_max_percent, 0.0f, 100.0f) / 100.0f;
        lay.max_bar_width_pt = row_width_pt * share;
        const float beside_room = row_width_pt * beside;
        const std::uint32_t unclipped = fits_in(lay.max_bar_width_pt);
        if (lay.requested_agents <= unclipped) {
            lay.rendered_lamps = lay.requested_agents;
            lay.bar_width_pt = static_cast<float>(lay.rendered_lamps) * cw +
                               static_cast<float>(lay.rendered_lamps - 1u) * gp;
            lay.drawn_width_pt = lay.bar_width_pt;
            lay.above = lay.drawn_width_pt > beside_room + 0.01f;
            return lay;
        }
        const float badge_room = badge_width_pt > 0.0f ? (badge_width_pt + gp) : 0.0f;
        lay.rendered_lamps = fits_in(std::max(0.0f, lay.max_bar_width_pt - badge_room));
        lay.clipped = true;
        lay.overflow_count = lay.requested_agents - lay.rendered_lamps;
        lay.bar_width_pt = static_cast<float>(lay.rendered_lamps) * cw +
                           static_cast<float>(lay.rendered_lamps - 1u) * gp;
        lay.drawn_width_pt = lay.bar_width_pt + badge_room;
        lay.above = lay.drawn_width_pt > beside_room + 0.01f;
        return lay;
    }
    lay.rendered_lamps = lay.requested_agents;
    lay.max_bar_width_pt = static_cast<float>(lay.requested_agents) * cw +
                           static_cast<float>(lay.requested_agents - 1u) * gp;
    lay.bar_width_pt = lay.max_bar_width_pt;
    lay.drawn_width_pt = lay.bar_width_pt;
    return lay;
}

void KnightRiderBar::set_layout_policy(float scanner_share_percent, float person_bubble_max_percent) noexcept {
    scanner_share_percent_ = std::clamp(scanner_share_percent, 1.0f, 100.0f);
    person_bubble_max_percent_ = std::clamp(person_bubble_max_percent, 0.0f, 100.0f);
    recompute_layout();
}

void KnightRiderBar::set_row_width(float row_width_pt, float zoom_k) noexcept {
    row_width_pt_ = std::max(0.0f, row_width_pt);
    zoom_k_ = std::max(0.25f, zoom_k);
    recompute_layout();
}

void KnightRiderBar::recompute_layout() {
    const std::uint32_t req = std::clamp<std::uint32_t>(agents_, 1u, kMaxActiveAgents);
    if (state_.look != sync::CursorLook::Pulse) {
        state_.requested_agents = 1;
        state_.lamp_count = 1;
        state_.overflow_count = 0;
        state_.clipped = false;
        state_.person_bubbles_above = false;
        state_.bar_width_pt = 17.3f * zoom_k_;
        state_.overflow_popup_text.clear();
        return;
    }
    const float cw = 17.3f * zoom_k_;
    const float gp = 4.0f * zoom_k_;
    auto measure_badge = [&](std::uint32_t over) noexcept -> float {
        std::uint32_t digits = 1u;
        for (std::uint32_t v = over; v >= 10u; v /= 10u) ++digits;
        const float pw = std::max(28.0f * zoom_k_,
                                  static_cast<float>(1u + digits) * 9.0f * zoom_k_ + 12.0f * zoom_k_);
        return pw + 2.0f * zoom_k_;
    };
    KnightRiderLayout lay = compute_knight_rider_layout(
        req, row_width_pt_, cw, gp, scanner_share_percent_, 0.0f, person_bubble_max_percent_);
    if (lay.clipped && lay.overflow_count > 0) {
        for (int pass = 0; pass < 2; ++pass) {
            const KnightRiderLayout next = compute_knight_rider_layout(
                req, row_width_pt_, cw, gp, scanner_share_percent_,
                measure_badge(lay.overflow_count), person_bubble_max_percent_);
            const bool same = (next.rendered_lamps == lay.rendered_lamps && next.above == lay.above);
            lay = next;
            if (same) break;
        }
    }
    state_.requested_agents = lay.requested_agents;
    state_.lamp_count = lay.rendered_lamps;
    state_.overflow_count = lay.overflow_count;
    state_.clipped = lay.clipped;
    state_.person_bubbles_above = lay.above;
    state_.bar_width_pt = lay.bar_width_pt;
    if (lay.clipped && lay.overflow_count > 0) {
        state_.overflow_popup_text = "+" + std::to_string(lay.overflow_count);
    } else {
        state_.overflow_popup_text.clear();
    }
}

void KnightRiderBar::apply_sync_cursor(sync::CursorState state,
                                       std::uint32_t active_agents,
                                       bool suppressed_reset) noexcept {
    raw_state_ = state;
    agents_ = std::min(active_agents, kMaxActiveAgents);
    if (state != sync::CursorState::Idle && state != sync::CursorState::None) {
        optimistic_working_ = false;
    }
    if (!suppressed_reset && raw_state_ == sync::CursorState::None && !optimistic_working_) {
        phase_sec_ = 0.0;
    }
    const bool keep_optimistic =
        optimistic_working_ && (state == sync::CursorState::Idle || state == sync::CursorState::None);
    state_.cursor_state = keep_optimistic ? sync::CursorState::Busy : raw_state_;
    state_.look = sync::cursor_look(state_.cursor_state);
    recompute_layout();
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
        recompute_layout();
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
    if (!std::isfinite(dt_sec) || dt_sec < 0.0) dt_sec = 0.0;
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
