#include "frame_rasterizer.h"
#include "handover_envelope.h"
#include "overlay_controller.h"
#include "surface_bridge.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

void check(bool cond, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL: " << msg << "\n";
        std::exit(1);
    }
}

void test_surface_bridge_stride_overflow_and_bounds() {
    auto bridge = nexus::app::application::make_surface_bridge();
    check(bridge != nullptr, "make_surface_bridge returned null");
    std::string err;

    // 0x40000001 * 4 wraps to 4 in uint32_t; must be rejected instead of allocating 4 bytes!
    check(!bridge->init(0x40000001u, 1u, err), "wrapping width_px=0x40000001 must be rejected");
    check(!bridge->init(65536u, 65536u, err), "oversized 65536x65536 surface must be rejected");
    check(bridge->init(64u, 64u, err), "valid 64x64 surface must succeed: " + err);

    std::uint32_t slot = 0;
    std::uint8_t* bgra = nullptr;
    std::uint32_t stride = 0;
    check(bridge->acquire_write_slot(slot, bgra, stride, err), "acquire_write_slot failed: " + err);
    check(bgra != nullptr && stride == 256u, "unexpected slot buffer/stride");

    nexus::core::interface::Surface meta{};
    nexus::core::platform::Handle handle{};
    const float inf = std::numeric_limits<float>::infinity();
    check(bridge->commit_and_export(slot, 1u, inf, meta, handle, err), "commit_and_export failed: " + err);
    check(std::isfinite(meta.scale) && meta.scale == 1.0f, "non-finite scale must fall back to 1.0f");
    bridge->shutdown();
}

void test_frame_rasterizer_nan_inf_and_overflow_safe() {
    std::vector<std::uint8_t> fb(64u * 64u * 4u, 0u);
    nexus::app::window::DrawCmd cmds[4]{};
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    const float inf_v = std::numeric_limits<float>::infinity();

    cmds[0].kind = nexus::app::window::DrawCmdKind::FillRect;
    cmds[0].rect = {nan_v, inf_v, 1e30f, -1e30f};
    cmds[0].rgba = 0xFFFFFFFFu;

    cmds[1].kind = nexus::app::window::DrawCmdKind::StrokeRect;
    cmds[1].rect = {4.0f, 4.0f, 32.0f, 32.0f};
    cmds[1].stroke_w = inf_v;
    cmds[1].rgba = 0xFF0000FFu;

    cmds[2].kind = nexus::app::window::DrawCmdKind::RoundedRect;
    cmds[2].rect = {8.0f, 8.0f, 16.0f, 16.0f};
    cmds[2].stroke_w = 1e25f;
    cmds[2].rgba = 0x00FF00FFu;
    cmds[2].secondary_rgba = 0x0000FFFFu;

    cmds[3].kind = nexus::app::window::DrawCmdKind::ClipPush;
    cmds[3].rect = {0.0f, 0.0f, 64.0f, 64.0f};

    nexus::app::window::RenderedFrame frame{};
    frame.cmds = cmds;
    frame.cmd_count = 4;

    nexus::app::application::RasterOverlayParams overlay{};
    overlay.visible = true;
    overlay.alpha = nan_v;
    overlay.zoom = inf_v;

    // Must not trigger float-to-int UB under UBSan or overflow on wrapping width_px.
    nexus::app::application::rasterize_frame_bgra8(frame, 64u, 64u, inf_v, overlay, fb.data(), 64u * 4u);
    overlay.alpha = 1.0f;
    overlay.zoom = 1.0f;
    nexus::app::application::rasterize_frame_bgra8(frame, 64u, 64u, 1.0f, overlay, fb.data(), 64u * 4u);
    nexus::app::application::rasterize_frame_bgra8(frame, 0x40000001u, 1u, 1.0f, overlay, fb.data(), 4u);
}

void test_handover_envelope_nan_and_reserve_dos_rejected() {
    nexus::app::application::AppWindowBridgeHandover src{};
    src.generation = 7u;
    src.views_scroll_y = std::numeric_limits<float>::quiet_NaN();
    auto bytes = nexus::app::application::encode_bridge_handover(src);
    nexus::app::application::AppWindowBridgeHandover dst{};
    check(!nexus::app::application::decode_bridge_handover(bytes.data(), bytes.size(), dst),
          "handover with NaN views_scroll_y must be rejected");
    check(dst.generation == 1u, "failed decode must leave output cleared");

    // Valid handover must round-trip cleanly.
    src.views_scroll_y = 12.5f;
    src.overlay_alpha = 0.75f;
    src.overlay_zoom = 0.95f;
    bytes = nexus::app::application::encode_bridge_handover(src);
    check(nexus::app::application::decode_bridge_handover(bytes.data(), bytes.size(), dst),
          "valid handover must decode");
    check(dst.generation == 7u && dst.views_scroll_y == 12.5f, "valid handover fields mismatch");
}

void test_overlay_controller_nan_sanitized() {
    nexus::app::application::OverlayController ctrl;
    const float nan_v = std::numeric_limits<float>::quiet_NaN();
    ctrl.restore_state(true, false, nan_v, nan_v, {});
    check(std::isfinite(ctrl.alpha()) && ctrl.alpha() == 0.0f, "NaN alpha must sanitize to 0.0f");
    check(std::isfinite(ctrl.zoom()) && ctrl.zoom() >= 0.9f, "NaN zoom must sanitize to finite min zoom");
}

} // namespace

int main() {
    test_surface_bridge_stride_overflow_and_bounds();
    test_frame_rasterizer_nan_inf_and_overflow_safe();
    test_handover_envelope_nan_and_reserve_dos_rejected();
    test_overlay_controller_nan_sanitized();
    std::cout << "application_security_test: all bounds, overflow, NaN/Inf & handover checks passed\n";
    return 0;
}
