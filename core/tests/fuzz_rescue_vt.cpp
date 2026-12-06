#include <cstddef>
#include <cstdint>
#include <vector>

#include "rescue/rescue.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace nexus::core;
    using namespace nexus::core::rescue;
    if (!data || size == 0) return 0;

    std::uint16_t cols = static_cast<std::uint16_t>(1u + (data[0] & 0x3Fu));
    std::uint16_t rows = static_cast<std::uint16_t>(1u + ((size > 1 ? data[1] : 12u) & 0x1Fu));

    RescueSession session;
    if (!session.init(cols, rows, 8).ok()) return 0;
    supervisor::StatusSnapshot snap{};
    snap.phase = supervisor::Phase::rescue;
    snap.rescue_reason = "fuzz";
    session.sync_supervisor(snap, 3);

    std::uint8_t pty_out[64]{};
    interface::RescueChord chord{};
    InputResult ires{};
    std::size_t off = size > 2 ? 2 : 0;
    while (off < size) {
        std::size_t chunk = (data[off] & 0x1Fu) + 1u;
        if (chunk > size - off) chunk = size - off;
        session.feed_pty(data + off, chunk);
        if ((data[off] & 0xE0u) == 0xE0u) {
            std::uint16_t nc = static_cast<std::uint16_t>(1u + (data[off] & 0x1Fu));
            std::uint16_t nr = static_cast<std::uint16_t>(1u + ((data[off] >> 1u) & 0x0Fu));
            (void)session.resize(nc, nr);
        } else if ((data[off] & 0xE0u) == 0x40u) {
            session.scroll_view(static_cast<std::int32_t>(static_cast<std::int8_t>(data[off])));
        } else if ((data[off] & 0xE0u) == 0x60u) {
            interface::Input in{};
            in.kind = interface::InputKind::key_down;
            in.key_sym = data[off];
            (void)session.on_input(in, chord, pty_out, sizeof(pty_out), ires);
        }
        off += chunk;
    }

    static std::vector<std::uint8_t> fb(96u * 64u * 4u, 0);
    RenderTarget rt{fb.data(), 96, 64, 96u * 4u, 1, RenderTarget::PixelFormat::bgra8};
    (void)session.render(rt);
    return 0;
}
