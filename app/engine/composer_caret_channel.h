// Frame-local caret geometry from the window app to the macOS presenter.
#pragma once

#include "app/window/widget_renderer.h"
#include "core/window/window.h"

#include <algorithm>
#include <cmath>

namespace nexus::app::engine::composer_caret {

inline constexpr char kChannelName[] = "app.window.composer-caret";
inline constexpr std::uint64_t kChannelId = 0x4e584341;
using core::window::TextCaret;

inline TextCaret capture(const window::RenderedFrame& frame, std::uint32_t width, std::uint32_t height, float scale = 1.0f) {
    TextCaret selected{};
    for (std::size_t i = 0; i < frame.cmd_count; ++i) {
        const auto& cmd = frame.cmds[i];
        const bool caret = cmd.kind == window::DrawCmdKind::PromptCaret;
        if (cmd.widget_id != frame.focused_widget_id ||
            (!caret && (selected.width != 0 || cmd.kind != window::DrawCmdKind::PromptSelection))) continue;
        const auto& rect = cmd.rect;
        if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.w) || !std::isfinite(rect.h)) return {};
        const auto clip = [scale](float value, std::uint32_t limit) {
            return static_cast<std::uint32_t>(std::round(std::clamp(value * scale, 0.0f, static_cast<float>(limit))));
        };
        const auto x = clip(rect.x, width), y = clip(rect.y, height);
        const auto right = scale == 1.0f
            ? clip(std::round(rect.x) + std::round(rect.w), width) : clip(rect.x + rect.w, width);
        const auto bottom = scale == 1.0f
            ? clip(std::round(rect.y) + std::round(rect.h), height) : clip(rect.y + rect.h, height);
        if (right > x && bottom > y) {
            if (caret) return {x, y, right - x, bottom - y};
            selected = {x, y, 1, bottom - y};
        }
    }
    return selected;
}

inline core::interface::Channel encode(const TextCaret& caret) {
    core::interface::Channel channel{core::interface::ChannelOp::data, kChannelId, kChannelName, {}, {}};
    channel.payload.reserve(16);
    for (const auto value : {caret.x, caret.y, caret.width, caret.height}) {
        for (unsigned shift = 0; shift < 32; shift += 8) channel.payload.push_back(static_cast<std::uint8_t>(value >> shift));
    }
    return channel;
}

inline bool decode(const core::interface::Channel& channel, TextCaret& caret) {
    if (channel.id != kChannelId || channel.op != core::interface::ChannelOp::data || channel.payload.size() != 16) return false;
    std::size_t offset = 0;
    for (auto* field : {&caret.x, &caret.y, &caret.width, &caret.height}) {
        *field = 0;
        for (unsigned shift = 0; shift < 32; shift += 8) *field |= static_cast<std::uint32_t>(channel.payload[offset++]) << shift;
    }
    return true;
}

} // namespace nexus::app::engine::composer_caret
