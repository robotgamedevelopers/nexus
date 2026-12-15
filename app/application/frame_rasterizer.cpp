#include "../window/prompt_lines.h"
#include "frame_rasterizer.h"
#include "app/window/transcript_glyph.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace nexus::app::application {
namespace {

struct PixelRect {
    int32_t x0 = 0;
    int32_t y0 = 0;
    int32_t x1 = 0;
    int32_t y1 = 0;
};

PixelRect intersect_rect(const PixelRect& a, const PixelRect& b) noexcept {
    PixelRect r{};
    r.x0 = (std::max)(a.x0, b.x0);
    r.y0 = (std::max)(a.y0, b.y0);
    r.x1 = (std::min)(a.x1, b.x1);
    r.y1 = (std::min)(a.y1, b.y1);
    if (r.x1 < r.x0) r.x1 = r.x0;
    if (r.y1 < r.y0) r.y1 = r.y0;
    return r;
}

std::uint8_t clamp_u8(int v) noexcept {
    if (v <= 0) return 0;
    if (v >= 255) return 255;
    return static_cast<std::uint8_t>(v);
}

void blend_px(std::uint8_t* bgra, std::uint32_t rgba, float alpha_mul) noexcept {
    const std::uint8_t sr = static_cast<std::uint8_t>((rgba >> 24) & 0xFFu);
    const std::uint8_t sg = static_cast<std::uint8_t>((rgba >> 16) & 0xFFu);
    const std::uint8_t sb = static_cast<std::uint8_t>((rgba >> 8) & 0xFFu);
    const std::uint8_t raw_a = static_cast<std::uint8_t>(rgba & 0xFFu);
    const float a = (static_cast<float>(raw_a) / 255.0f) * alpha_mul;
    if (a <= 0.001f) return;
    if (a >= 0.999f) {
        bgra[0] = sb;
        bgra[1] = sg;
        bgra[2] = sr;
        bgra[3] = 255u;
        return;
    }
    const float inv = 1.0f - a;
    bgra[0] = clamp_u8(static_cast<int>(std::lround(static_cast<float>(sb) * a + static_cast<float>(bgra[0]) * inv)));
    bgra[1] = clamp_u8(static_cast<int>(std::lround(static_cast<float>(sg) * a + static_cast<float>(bgra[1]) * inv)));
    bgra[2] = clamp_u8(static_cast<int>(std::lround(static_cast<float>(sr) * a + static_cast<float>(bgra[2]) * inv)));
    bgra[3] = clamp_u8(static_cast<int>(std::lround(255.0f * (a + (static_cast<float>(bgra[3]) / 255.0f) * inv))));
}

void fill_rect_clipped(
    std::uint8_t* dst,
    std::uint32_t stride,
    const PixelRect& bounds,
    const PixelRect& clip,
    std::uint32_t rgba,
    float alpha_mul) noexcept {
    const PixelRect r = intersect_rect(bounds, clip);
    for (int32_t y = r.y0; y < r.y1; ++y) {
        std::uint8_t* row = dst + static_cast<std::size_t>(y) * stride;
        for (int32_t x = r.x0; x < r.x1; ++x) {
            blend_px(row + static_cast<std::size_t>(x) * 4u, rgba, alpha_mul);
        }
    }
}

void stroke_rect_clipped(
    std::uint8_t* dst,
    std::uint32_t stride,
    const PixelRect& bounds,
    const PixelRect& clip,
    int32_t thick,
    std::uint32_t rgba,
    float alpha_mul) noexcept {
    if (bounds.x1 <= bounds.x0 || bounds.y1 <= bounds.y0 || thick <= 0) return;
    fill_rect_clipped(dst, stride, {bounds.x0, bounds.y0, bounds.x1, (std::min)(bounds.y1, bounds.y0 + thick)}, clip, rgba, alpha_mul);
    fill_rect_clipped(dst, stride, {bounds.x0, (std::max)(bounds.y0, bounds.y1 - thick), bounds.x1, bounds.y1}, clip, rgba, alpha_mul);
    fill_rect_clipped(dst, stride, {bounds.x0, bounds.y0, (std::min)(bounds.x1, bounds.x0 + thick), bounds.y1}, clip, rgba, alpha_mul);
    fill_rect_clipped(dst, stride, {(std::max)(bounds.x0, bounds.x1 - thick), bounds.y0, bounds.x1, bounds.y1}, clip, rgba, alpha_mul);
}

// Compact 3x5 bitmap glyph rows (3 bits per row, 5 rows = 15 bits) for clear visual text markers.
std::uint16_t glyph_3x5(char c) noexcept {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
    switch (c) {
    case 'A': return 0b010'101'111'101'101;
    case 'B': return 0b110'101'110'101'110;
    case 'C': return 0b011'100'100'100'011;
    case 'D': return 0b110'101'101'101'110;
    case 'E': return 0b111'100'110'100'111;
    case 'F': return 0b111'100'110'100'100;
    case 'G': return 0b011'100'101'101'011;
    case 'H': return 0b101'101'111'101'101;
    case 'I': return 0b111'010'010'010'111;
    case 'J': return 0b001'001'001'101'010;
    case 'K': return 0b101'101'110'101'101;
    case 'L': return 0b100'100'100'100'111;
    case 'M': return 0b101'111'111'101'101;
    case 'N': return 0b101'111'111'111'101;
    case 'O': return 0b010'101'101'101'010;
    case 'P': return 0b110'101'110'100'100;
    case 'Q': return 0b010'101'101'110'011;
    case 'R': return 0b110'101'110'101'101;
    case 'S': return 0b011'100'010'001'110;
    case 'T': return 0b111'010'010'010'010;
    case 'U': return 0b101'101'101'101'111;
    case 'V': return 0b101'101'101'101'010;
    case 'W': return 0b101'101'111'111'101;
    case 'X': return 0b101'101'010'101'101;
    case 'Y': return 0b101'101'010'010'010;
    case 'Z': return 0b111'001'010'100'111;
    case '0': return 0b111'101'101'101'111;
    case '1': return 0b010'110'010'010'111;
    case '2': return 0b110'001'010'100'111;
    case '3': return 0b110'001'010'001'110;
    case '4': return 0b101'101'111'001'001;
    case '5': return 0b111'100'110'001'110;
    case '6': return 0b011'100'111'101'111;
    case '7': return 0b111'001'010'010'010;
    case '8': return 0b111'101'111'101'111;
    case '9': return 0b111'101'111'001'110;
    case '-': return 0b000'000'111'000'000;
    case '.': return 0b000'000'000'000'010;
    case ':': return 0b000'010'000'010'000;
    case '/': return 0b001'001'010'100'100;
    case ' ': return 0b000'000'000'000'000;
    default:  return 0b111'101'101'101'111;
    }
}

void draw_text_clipped(
    std::uint8_t* dst,
    std::uint32_t stride,
    const PixelRect& rect,
    const PixelRect& clip,
    std::string_view text,
    std::uint32_t rgba,
    float alpha_mul,
    float cell_advance = 0.0f) noexcept {
    const bool prompt = cell_advance > 0.0f;
    const int32_t cy = prompt ? rect.y0 + std::max(0, (rect.y1 - rect.y0 - 5) / 2) : rect.y0 + 2;
    for (std::size_t col = 0; !text.empty() && (prompt || col < 64); ++col) {
        const int32_t cx = prompt
            ? rect.x0 + static_cast<int32_t>(std::lround(static_cast<float>(col) * cell_advance))
            : rect.x0 + 2 + 4 * static_cast<int32_t>(col);
        if (cx + 3 > rect.x1) break;
        const auto scalar = prompt ? window::take_prompt_bitmap_cell(text) : static_cast<unsigned char>(text.front());
        if (!prompt) text.remove_prefix(1);
        const std::uint16_t bits = glyph_3x5(scalar < 0x80u ? static_cast<char>(scalar) : '?');
        for (int row = 0; row < 5; ++row) {
            for (int col = 0; col < 3; ++col) {
                const int bit = (4 - row) * 3 + (2 - col);
                if (((bits >> bit) & 1u) != 0u) {
                    const int32_t px = cx + col;
                    const int32_t py = cy + row;
                    if (px >= clip.x0 && px < clip.x1 && py >= clip.y0 && py < clip.y1) {
                        blend_px(dst + static_cast<std::size_t>(py) * stride + static_cast<std::size_t>(px) * 4u, rgba, alpha_mul);
                    }
                }
            }
        }
    }
}

void draw_transcript_line(
    std::uint8_t* dst,
    std::uint32_t stride,
    const PixelRect& rect,
    const PixelRect& clip,
    std::string_view text,
    std::uint32_t rgba,
    float alpha,
    float scale) noexcept {
    const auto baseline = rect.y0 + static_cast<int>(std::lround(2.0f * scale));
    const auto font_width = NEXUS_RESCUE_FONT_WIDTH * scale;
    const auto font_height = std::max(1, static_cast<int>(std::lround(NEXUS_RESCUE_FONT_HEIGHT * scale)));
    const auto start_y = std::max(clip.y0, baseline);
    const auto end_y = std::min({clip.y1, rect.y1, baseline + font_height});
    const auto right = std::min(rect.x1, clip.x1);
    for (std::size_t cell = 0; !text.empty(); ++cell) {
        const auto left = rect.x0 + static_cast<int>(std::lround(cell * font_width));
        if (left >= right) break;
        const auto end = rect.x0 + static_cast<int>(std::lround((cell + 1) * font_width));
        const auto glyph = window::transcript_glyph_8x16(window::take_glyph_scalar(text));
        for (auto y = start_y; y < end_y; ++y) {
            const auto mask = glyph[(y - baseline) * NEXUS_RESCUE_FONT_HEIGHT / font_height];
            for (auto x = std::max(left, clip.x0); x < std::min(end, right); ++x) {
                if (mask & (0x80u >> ((x - left) * NEXUS_RESCUE_FONT_WIDTH / (end - left)))) {
                    blend_px(dst + static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) * 4u,
                             rgba, alpha);
                }
            }
        }
    }
}

PixelRect transform_rect(
    const window::Rect& r,
    float scale,
    float cx,
    float cy,
    float zoom,
    int32_t max_w,
    int32_t max_h,
    bool clamp_origin = true) noexcept {
    const float sx = r.x * scale;
    const float sy = r.y * scale;
    const float sw = r.w * scale;
    const float sh = r.h * scale;
    const float zx0 = cx + (sx - cx) * zoom;
    const float zy0 = cy + (sy - cy) * zoom;
    const float zx1 = cx + ((sx + sw) - cx) * zoom;
    const float zy1 = cy + ((sy + sh) - cy) * zoom;
    PixelRect out{};
    out.x0 = static_cast<int32_t>(std::floor(zx0));
    out.y0 = static_cast<int32_t>(std::floor(zy0));
    if (clamp_origin) {
        out.x0 = std::clamp(out.x0, int32_t{0}, max_w);
        out.y0 = std::clamp(out.y0, int32_t{0}, max_h);
    }
    out.x1 = (std::max)(out.x0, (std::min)(max_w, static_cast<int32_t>(std::ceil(zx1))));
    out.y1 = (std::max)(out.y0, (std::min)(max_h, static_cast<int32_t>(std::ceil(zy1))));
    return out;
}

} // namespace

void rasterize_frame_bgra8(
    const window::RenderedFrame& frame,
    std::uint32_t width_px,
    std::uint32_t height_px,
    float scale,
    const RasterOverlayParams& overlay,
    std::uint8_t* dst_bgra,
    std::uint32_t dst_stride_bytes) noexcept {
    if (!dst_bgra || width_px == 0 || height_px == 0 || dst_stride_bytes < width_px * 4u) return;

    const float eff_scale = scale > 0.0f ? scale : 1.0f;
    const float alpha = (!overlay.visible) ? 0.0f : (std::max)(0.0f, (std::min)(1.0f, overlay.alpha));
    const float zoom = (std::max)(0.5f, (std::min)(1.5f, overlay.zoom));
    const int32_t iw = static_cast<int32_t>(width_px);
    const int32_t ih = static_cast<int32_t>(height_px);
    const PixelRect full{0, 0, iw, ih};

    const std::uint32_t clear_bg = overlay.visible ? overlay.background_rgba : 0x00000000u;
    const std::uint8_t br = static_cast<std::uint8_t>((clear_bg >> 24) & 0xFFu);
    const std::uint8_t bg = static_cast<std::uint8_t>((clear_bg >> 16) & 0xFFu);
    const std::uint8_t bb = static_cast<std::uint8_t>((clear_bg >> 8) & 0xFFu);
    const std::uint8_t ba = overlay.visible ? clamp_u8(static_cast<int>(std::lround(alpha * 255.0f))) : 0u;
    for (std::uint32_t y = 0; y < height_px; ++y) {
        std::uint8_t* row = dst_bgra + static_cast<std::size_t>(y) * dst_stride_bytes;
        for (std::uint32_t x = 0; x < width_px; ++x) {
            std::uint8_t* p = row + static_cast<std::size_t>(x) * 4u;
            p[0] = overlay.visible ? clamp_u8(static_cast<int>(std::lround(static_cast<float>(bb) * alpha))) : 0u;
            p[1] = overlay.visible ? clamp_u8(static_cast<int>(std::lround(static_cast<float>(bg) * alpha))) : 0u;
            p[2] = overlay.visible ? clamp_u8(static_cast<int>(std::lround(static_cast<float>(br) * alpha))) : 0u;
            p[3] = ba;
        }
    }
    if (!overlay.visible || alpha <= 0.01f) return;

    const float cx = static_cast<float>(width_px) * 0.5f;
    const float cy = static_cast<float>(height_px) * 0.5f;
    std::vector<PixelRect> clips;
    clips.reserve(16);
    clips.push_back(full);

    if (frame.cmds != nullptr) {
        for (std::size_t i = 0; i < frame.cmd_count; ++i) {
            const window::DrawCmd& cmd = frame.cmds[i];
            const PixelRect& clip = clips.back();
            const PixelRect pr = transform_rect(cmd.rect, eff_scale, cx, cy, zoom, iw, ih,
                                                cmd.kind != window::DrawCmdKind::TranscriptLine);
            switch (cmd.kind) {
            case window::DrawCmdKind::ClipPush:
                clips.push_back(intersect_rect(clip, pr));
                break;
            case window::DrawCmdKind::ClipPop:
                if (clips.size() > 1) clips.pop_back();
                break;
            case window::DrawCmdKind::FillRect:
            case window::DrawCmdKind::BadgePill:
            case window::DrawCmdKind::CursorCell:
            case window::DrawCmdKind::KnightRiderLamp:
            case window::DrawCmdKind::MeterFill:
            case window::DrawCmdKind::PromptSelection:
            case window::DrawCmdKind::LockScreenOverlay:
                fill_rect_clipped(dst_bgra, dst_stride_bytes, pr, clip, cmd.rgba, alpha);
                break;
            case window::DrawCmdKind::PromptCaret:
                fill_rect_clipped(
                    dst_bgra,
                    dst_stride_bytes,
                    {pr.x0, pr.y0, (std::max)(pr.x0 + 2, pr.x1), (std::max)(pr.y0 + 2, pr.y1)},
                    clip,
                    cmd.rgba,
                    alpha);
                break;
            case window::DrawCmdKind::RoundedRect:
            case window::DrawCmdKind::DiagnosticOverlay:
                fill_rect_clipped(dst_bgra, dst_stride_bytes, pr, clip, cmd.rgba, alpha);
                if (cmd.secondary_rgba != 0) {
                    const int32_t thick = (std::max)(int32_t{1}, static_cast<int32_t>(std::ceil(cmd.stroke_w * eff_scale)));
                    stroke_rect_clipped(dst_bgra, dst_stride_bytes, pr, clip, thick, cmd.secondary_rgba, alpha);
                }
                break;
            case window::DrawCmdKind::StrokeRect:
                stroke_rect_clipped(
                    dst_bgra,
                    dst_stride_bytes,
                    pr,
                    clip,
                    (std::max)(int32_t{1}, static_cast<int32_t>(std::ceil(cmd.stroke_w * eff_scale))),
                    cmd.rgba,
                    alpha);
                break;
            case window::DrawCmdKind::SparklineSegment: {
                const PixelRect seg{
                    (std::min)(pr.x0, pr.x1),
                    (std::min)(pr.y0, pr.y1),
                    (std::max)(pr.x0 + 2, pr.x1),
                    (std::max)(pr.y0 + 2, pr.y1)};
                fill_rect_clipped(dst_bgra, dst_stride_bytes, seg, clip, cmd.rgba, alpha);
                break;
            }
            case window::DrawCmdKind::PromptText:
                draw_text_clipped(dst_bgra, dst_stride_bytes, pr, intersect_rect(clip, pr),
                                  cmd.text, cmd.rgba, alpha, cmd.aux_f32 * eff_scale * zoom);
                break;
            case window::DrawCmdKind::TextRun:
                draw_text_clipped(dst_bgra, dst_stride_bytes, pr, clip, cmd.text, cmd.rgba, alpha);
                break;
            case window::DrawCmdKind::TranscriptLine:
                draw_transcript_line(dst_bgra, dst_stride_bytes, pr, clip, cmd.text, cmd.rgba, alpha, eff_scale * zoom);
                break;
            }
        }
    }

    // Stamp deterministic candidate accent beacon bar at bottom-right so readback distinguishes builds and alpha.
    const PixelRect accent_box{
        (std::max)(int32_t{0}, iw - 32),
        (std::max)(int32_t{0}, ih - 12),
        iw,
        ih};
    fill_rect_clipped(dst_bgra, dst_stride_bytes, accent_box, full, overlay.accent_rgba, alpha);
}

} // namespace nexus::app::application
