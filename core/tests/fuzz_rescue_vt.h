#ifndef NEXUS_CORE_TESTS_FUZZ_RESCUE_VT_H
#define NEXUS_CORE_TESTS_FUZZ_RESCUE_VT_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include "rescue/rescue.h"

namespace nexus::core::fuzz {

inline std::uint32_t rescue_read_u32_le(const std::uint8_t* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8u) |
           (static_cast<std::uint32_t>(p[2]) << 16u) | (static_cast<std::uint32_t>(p[3]) << 24u);
}

inline void fuzz_rescue_vt_one(const std::uint8_t* data, std::size_t size) {
    using namespace nexus::core;
    using namespace nexus::core::rescue;
    if (!data || size == 0) return;

    const std::uint16_t cols = static_cast<std::uint16_t>(1u + (data[0] & 0x3Fu));
    const std::uint16_t rows = static_cast<std::uint16_t>(1u + ((size > 1 ? data[1] : 12u) & 0x1Fu));

    RescueSession session;
    if (!session.init(cols, rows, 8).ok()) return;
    supervisor::StatusSnapshot snap{};
    snap.phase = supervisor::Phase::rescue;
    snap.rescue_reason = "fuzz";
    session.sync_supervisor(snap, 3);
    if ((data[0] & 0x80u) != 0u) session.activate_chord();

    std::uint8_t pty_out[64]{};
    interface::RescueChord chord{};
    InputResult ires{};
    std::size_t off = size > 2 ? 2u : 0u;
    while (off < size) {
        std::size_t chunk = static_cast<std::size_t>(data[off] & 0x1Fu) + 1u;
        if (chunk > size - off) chunk = size - off;
        session.feed_pty(data + off, chunk);

        const std::uint8_t op = static_cast<std::uint8_t>(data[off] & 0xE0u);
        if (op == 0x20u) {
            interface::Input in{};
            in.kind = interface::InputKind::text;
            in.text.assign(reinterpret_cast<const char*>(data + off), chunk);
            const std::size_t txt_off = (chunk > 1u && (data[off] & 1u) != 0u) ? 1u : 0u;
            const std::size_t cap = (data[off] & 2u) != 0u ? 4u : sizeof(pty_out);
            (void)session.on_input(in, chord, pty_out, cap, ires, txt_off);
            (void)encode_paste(data + off, chunk, (data[off] & 4u) != 0u, pty_out, sizeof(pty_out));
        } else if (op == 0x40u) {
            session.scroll_view(static_cast<std::int32_t>(static_cast<std::int8_t>(data[off])));
        } else if (op == 0x60u) {
            interface::Input in{};
            in.kind = interface::InputKind::key_down;
            in.key_sym = data[off];
            if (off + 1u < size) {
                in.modifiers = data[off + 1u];
                if ((data[off] & 0x0Cu) == 0x0Cu) {
                    in.key_sym = (data[off] & 1u) ? 0xFF55u : 0xFF56u;  // PageUp / PageDown
                    in.modifiers |= interface::mod::shift;
                }
            }
            (void)session.on_input(in, chord, pty_out, sizeof(pty_out), ires);
        } else if (op == 0x80u) {
            interface::Input in{};
            in.kind = interface::InputKind::scroll;
            static constexpr float kEdgeScroll[8] = {
                0.0f, 3.0f, -3.0f, 1e20f, -1e20f,
                std::numeric_limits<float>::infinity(),
                -std::numeric_limits<float>::infinity(),
                std::numeric_limits<float>::quiet_NaN(),
            };
            if (size - off >= 5u && (data[off] & 0x08u) != 0u) {
                float dy = 0.0f;
                std::memcpy(&dy, data + off + 1u, sizeof(dy));
                in.dy = dy;
            } else {
                in.dy = kEdgeScroll[data[off] & 0x07u];
            }
            (void)session.on_input(in, chord, pty_out, sizeof(pty_out), ires);
        } else if (op == 0xA0u) {
            session.mark_good_build_ready((data[off] & 1u) != 0u);
            if ((data[off] & 2u) != 0u) {
                (void)session.try_return_to_app();
                session.sync_supervisor(snap, 3);
            }
        } else if (op == 0xC0u) {
            const char* seq = (data[off] & 1u) ? "\x1b[?1049h" : "\x1b[?1049l";
            session.feed_pty(reinterpret_cast<const std::uint8_t*>(seq), 8u);
        } else if (op == 0xE0u) {
            const std::uint16_t nc = static_cast<std::uint16_t>(1u + (data[off] & 0x1Fu));
            const std::uint16_t nr = static_cast<std::uint16_t>(1u + ((data[off] >> 1u) & 0x0Fu));
            (void)session.resize(nc, nr);
        }
        off += chunk;
    }

    static std::vector<std::uint8_t> fb(96u * 64u * 4u, 0);
    const std::uint8_t sc = static_cast<std::uint8_t>(1u + (data[0] & 3u));
    const RenderTarget::PixelFormat fmt =
        (data[0] & 4u) != 0u ? RenderTarget::PixelFormat::rgba8 : RenderTarget::PixelFormat::bgra8;
    RenderTarget rt{fb.data(), 96u, 64u, 96u * 4u, sc, fmt};
    (void)session.render(rt);

    // Exercise render_frame stride/bounds checks (including uint32_t width_px * 4 wraparound) safely.
    {
        std::uint32_t rw = 0x40000000u;
        std::uint32_t rh = 16u;
        std::uint32_t rstride = 16u;
        if (size >= 14u && (data[size - 1u] & 0x03u) == 0u) {
            rw = rescue_read_u32_le(data + size - 12u);
            rh = 1u + (rescue_read_u32_le(data + size - 8u) & 0x3Fu);
            rstride = rescue_read_u32_le(data + size - 4u);
        } else if ((data[0] & 0x03u) == 1u) {
            rw = 0u;
            rh = 16u;
            rstride = 16u;
        }
        if (rw == 0u || rh == 0u ||
            static_cast<std::uint64_t>(rstride) < static_cast<std::uint64_t>(rw) * 4ull ||
            static_cast<std::uint64_t>(rh) * rstride <= fb.size()) {
            RenderTarget probe{fb.data(), rw, rh, rstride, sc, fmt};
            (void)render_frame(session.grid(), session.banner(), probe);
        }
    }

    // Exercise DisplayRuntime::open (bounds, headless presenter, scale clamping).
    {
        static constexpr float kEdgeScales[8] = {
            0.0f, 1.0f, 2.5f, 8.0f, -2.0f,
            std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity(),
            std::numeric_limits<float>::quiet_NaN(),
        };
        DisplayRuntime dr;
        window::WindowOptions wopts;
        wopts.headless = true;
        const std::uint8_t mode = static_cast<std::uint8_t>(data[size - 1u] & 0x07u);
        if (mode < 4u) {
            wopts.rescue_width_px = 64u + static_cast<std::uint32_t>(data[0] & 0x3Fu);
            wopts.rescue_height_px = 48u + static_cast<std::uint32_t>((size > 1u ? data[1] : 0u) & 0x3Fu);
        } else if (mode == 4u) {
            wopts.rescue_width_px = 0u;
            wopts.rescue_height_px = 64u;
        } else if (mode == 5u) {
            wopts.rescue_width_px = 8193u;
            wopts.rescue_height_px = 64u;
        } else {
            wopts.rescue_width_px = 64u;
            wopts.rescue_height_px = 64u;
            wopts.initial.width_px = 0u;
        }
        if (size >= 8u && (data[size - 1u] & 0x08u) != 0u) {
            float sc_f = 1.0f;
            std::memcpy(&sc_f, data + size - 4u, sizeof(sc_f));
            wopts.initial.scale = sc_f;
        } else {
            wopts.initial.scale = kEdgeScales[data[size - 1u] & 0x07u];
        }
        (void)clamp_display_scale(wopts.initial.scale);
        (void)dr.open(wopts);
        dr.close();
    }
}

}  // namespace nexus::core::fuzz

#endif
