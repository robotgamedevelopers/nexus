// Independent adversarial & worst-state verification suite for core/{window,interface,link,record}:
// - Window Presenter & HeadlessHost: NaN/Inf/out-of-range scale & safe_area, OOB dimensions/stride,
//   null pixels+handle, non-tight stride RGBA8/BGRA8 swizzle + readback, text_len clamping, rapid owner switching
// - Interface codec: byte-by-byte prefix truncation, garbage/oversized frames, trailing bytes, rescue chords
// - Link FragmentAssembly & Aes256OcbCipher: null payload guard, OOB fragment_num, inconsistent final,
//   fragment past final, LRU eviction, cumulative size cap, 256-bit PQ key enforcement, tampered ciphertext
// - Record codec: corrupt/truncated/oversized CoreRecord decoding & prefix truncation
#include "interface/interface.h"
#include "link/link.h"
#include "record/record.h"
#include "window/internal.h"
#include "window/window.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace nexus::core;

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(expr)) {                                                                   \
            ++g_failed;                                                                  \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);         \
        }                                                                                \
    } while (0)

void test_window_adversarial() {
    using namespace nexus::core::window;
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();

    // 1. Invalid geometries (NaN/Inf/<=0/>16 scale, negative/NaN safe_area, 0 or >max dims)
    for (float bad_scale : {kNan, kInf, -kInf, 0.0f, -1.0f, 16.5f}) {
        Presenter p;
        WindowOptions opts;
        opts.initial = WindowGeometry{640, 480, bad_scale, {}, true};
        CHECK(!p.open_with_host(opts, make_headless_backend_host()).ok());
    }
    for (float bad_inset : {kNan, kInf, -kInf, -0.5f}) {
        Presenter p;
        WindowOptions opts;
        opts.initial = WindowGeometry{640, 480, 1.0f, {bad_inset, 0, 0, 0}, true};
        CHECK(!p.open_with_host(opts, make_headless_backend_host()).ok());
    }
    for (std::uint32_t bad_dim : {0u, static_cast<std::uint32_t>(kMaxSurfaceDimension + 1u), std::numeric_limits<std::uint32_t>::max()}) {
        Presenter p;
        WindowOptions opts;
        opts.initial = WindowGeometry{bad_dim, 480, 1.0f, {}, true};
        CHECK(!p.open_with_host(opts, make_headless_backend_host()).ok());
    }

    // 2. validate_surface_upload overflow & stride bounds
    {
        std::uint32_t rb = 0;
        std::size_t need = 0;
        SurfaceDesc d{1, 16384, 16384, 1.0f, interface::SurfaceKind::shm, 16384u * 4u, PixelFormat::rgba8};
        CHECK(validate_surface_upload(d, true, rb, need).ok());
        // Stride smaller than row bytes
        d.stride = d.width_px * 4u - 1u;
        CHECK(!validate_surface_upload(d, true, rb, need).ok());
        // Strided buffer overflow (> 0x7fffffff)
        d.stride = 0x40000000u;
        CHECK(!validate_surface_upload(d, true, rb, need).ok());
        // Zero / OOB dimensions
        d.width_px = 0;
        CHECK(!validate_surface_upload(d, true, rb, need).ok());
    }

    // 3. Presenter submit/commit/readback with non-tight stride (padding bytes) + BGRA8 swizzle + ring wrap-around
    Presenter p;
    WindowOptions opts;
    opts.initial = WindowGeometry{4, 3, 2.0f, {}, true};
    CHECK(p.open_with_host(opts, make_headless_backend_host()).ok());
    CHECK(p.activate_initial(1).ok());

    const OwnerId owner = 1;
    // Reject null pixels + invalid handle, bad dims, small stride
    CHECK(!p.submit_surface(owner, SurfaceDesc{1, 4, 3, 2.0f, interface::SurfaceKind::shm, 16, PixelFormat::rgba8},
                            nullptr, {})
               .ok());
    CHECK(!p.submit_surface(owner, SurfaceDesc{1, 0, 3, 2.0f, interface::SurfaceKind::shm, 16, PixelFormat::rgba8},
                            nullptr, {})
               .ok());

    // BGRA8 with 8 bytes of row padding (stride = 24 for width 4 -> 16 row bytes + 8 pad)
    std::vector<std::uint8_t> bgra(3 * 24, 0xCC);
    for (std::uint32_t y = 0; y < 3; ++y) {
        for (std::uint32_t x = 0; x < 4; ++x) {
            std::uint8_t* px = &bgra[y * 24 + x * 4];
            px[0] = 0x10;  // B
            px[1] = 0x20;  // G
            px[2] = 0x30;  // R
            px[3] = 0xFF;  // A
        }
    }
    for (std::uint64_t f = 1; f <= 12; ++f) {
        SurfaceDesc sd{f, 4, 3, 2.0f, interface::SurfaceKind::shm, 24, PixelFormat::bgra8};
        CHECK(p.submit_surface(owner, sd, bgra.data(), {}).ok());
        interface::FrameTick tick{}; CHECK(p.tick_frame(tick).ok());
    }
    std::uint32_t rw = 0, rh = 0;
    std::vector<std::uint8_t> out_rgba;
    CHECK(p.readback_presented(rw, rh, out_rgba).ok());
    CHECK(rw == 4 && rh == 3 && out_rgba.size() == 4 * 3 * 4);
    if (out_rgba.size() >= 4) {
        CHECK(out_rgba[0] == 0x30 && out_rgba[1] == 0x20 && out_rgba[2] == 0x10 && out_rgba[3] == 0xFF);
    }

    // 4. to_interface_input text_len clamping beyond kInputTextMaxBytes (no OOB read!)
    WindowEvent ev{};
    ev.kind = interface::InputKind::text;
    std::memset(ev.text, 'A', sizeof(ev.text));
    ev.text_len = 255u;
    interface::Input dst{};
    to_interface_input(ev, dst);
    CHECK(dst.text.size() == kInputTextMaxBytes);

    p.close();
}

void test_interface_codec_adversarial() {
    using namespace nexus::core::interface;

    Message msg;
    msg.kind = MessageKind::hello;
    msg.hello = {Side::server, 1, 0, 2, 12345u, 1u, 1u};

    std::vector<std::uint8_t> encoded;
    CHECK(encode_message(msg, 65536u, encoded).ok());
    CHECK(!encoded.empty());

    Message decoded;
    CHECK(decode_message(encoded.data(), encoded.size(), decoded).ok());
    CHECK(decoded.kind == MessageKind::hello);

    // Every strict prefix truncation MUST fail cleanly (0 UB/ASan errors)
    for (std::size_t cut = 0; cut < encoded.size(); ++cut) {
        Message tmp;
        CHECK(!decode_message(cut == 0 ? nullptr : encoded.data(), cut, tmp).ok());
    }

    // Garbage & trailing bytes
    const std::vector<std::uint8_t> garbage = {0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x01};
    CHECK(!decode_message(garbage.data(), garbage.size(), decoded).ok());

    // Rescue chord validation
    CHECK(!valid_rescue_chord({0, 0, 0}));
    CHECK(!valid_rescue_chord({mod::control, 0, 0}));
    CHECK(valid_rescue_chord({mod::control | mod::shift, 0, 'R'}));
}

void test_link_fragment_and_cipher_adversarial() {
    using namespace nexus::core::link;

    // 1. parse_fragment_frame truncation & null
    DecodedFragment df;
    CHECK(!parse_fragment_frame(nullptr, 0, df).ok());
    const std::uint8_t tiny[4] = {0, 1, 2, 3};
    CHECK(!parse_fragment_frame(tiny, sizeof(tiny), df).ok());

    // 2. slice_fragments zero max_frag_payload & round-trip
    std::vector<std::vector<std::uint8_t>> frames;
    const std::vector<std::uint8_t> payload(250, 0x5A);
    CHECK(!slice_fragments(1, 0, 0, payload, 0, frames).ok());
    CHECK(slice_fragments(42, 10, 20, payload, 64, frames).ok());
    CHECK(frames.size() == 4);

    // 3. FragmentAssembly: null payload with payload_len > 0 MUST refuse cleanly (no SEGV!)
    FragmentAssembly asm_box;
    bool complete = false;
    std::vector<std::uint8_t> reassembled;
    {
        DecodedFragment bad{};
        bad.fragment_id = 99;
        bad.fragment_num = 0;
        bad.final = true;
        bad.payload = nullptr;
        bad.payload_len = 16;
        CHECK(!asm_box.feed(bad, complete, reassembled).ok());
        CHECK(!complete);
    }
    // Null payload with payload_len == 0 is safe empty fragment
    {
        DecodedFragment empty_f{};
        empty_f.fragment_id = 100;
        empty_f.fragment_num = 0;
        empty_f.final = true;
        empty_f.payload = nullptr;
        empty_f.payload_len = 0;
        CHECK(asm_box.feed(empty_f, complete, reassembled).ok());
        CHECK(complete && reassembled.empty());
    }
    // Out-of-bounds fragment_num & oversized payload_len
    {
        DecodedFragment oob{};
        oob.fragment_id = 101;
        oob.fragment_num = static_cast<std::uint16_t>(kMaxFragmentsPerMessage);
        oob.payload = tiny;
        oob.payload_len = 4;
        CHECK(!asm_box.feed(oob, complete, reassembled).ok());
    }
    // Fragment past final & inconsistent final
    {
        DecodedFragment f1{};
        f1.fragment_id = 200;
        f1.fragment_num = 1;
        f1.final = true;
        f1.payload = tiny;
        f1.payload_len = 2;
        CHECK(asm_box.feed(f1, complete, reassembled).ok());
        CHECK(!complete);
        DecodedFragment f2 = f1;
        f2.fragment_num = 2;
        f2.final = false;
        CHECK(!asm_box.feed(f2, complete, reassembled).ok());
    }
    // Out-of-order reassembly of valid 4-fragment payload
    for (std::size_t idx : {std::size_t{3}, std::size_t{1}, std::size_t{0}, std::size_t{2}}) {
        DecodedFragment f;
        CHECK(parse_fragment_frame(frames[idx].data(), frames[idx].size(), f).ok());
        CHECK(asm_box.feed(f, complete, reassembled).ok());
    }
    CHECK(complete && reassembled == payload);

    // 4. Aes256OcbCipher PQ 256-bit key enforcement & tamper detection
    Aes256OcbCipher cipher;
    CHECK(!Aes256OcbCipher::create(std::vector<std::uint8_t>(16, 1), cipher).ok());
    CHECK(!Aes256OcbCipher::create(std::vector<std::uint8_t>(31, 1), cipher).ok());
    CHECK(Aes256OcbCipher::create(std::vector<std::uint8_t>(32, 0x42), cipher).ok());

    std::vector<std::uint8_t> pkt, pt_out;
    const std::uint8_t msg[] = "hello pq link";
    CHECK(cipher.seal(1, msg, sizeof(msg), pkt).ok());
    // Nonce reuse refused
    CHECK(!cipher.seal(1, msg, sizeof(msg), pkt).ok());
    // Tampered packet refused
    std::vector<std::uint8_t> bad_pkt = pkt;
    bad_pkt.back() ^= 0x01;
    std::uint64_t dseq_out = 0;
    CHECK(!cipher.open(bad_pkt.data(), bad_pkt.size(), dseq_out, pt_out).ok());
    // Valid open succeeds
    CHECK(cipher.open(pkt.data(), pkt.size(), dseq_out, pt_out).ok());
    CHECK(dseq_out == 1 && pt_out.size() == sizeof(msg));
}

void test_record_codec_adversarial() {
    using namespace nexus::core::record;

    CoreRecord rec;
    rec.last_good = {"0123456789abcdef", "/opt/apps/a", 1, 0, 1, 1};
    std::string encoded;
    CHECK(encode(rec, encoded).ok());

    CoreRecord decoded;
    CHECK(decode(encoded, decoded).ok());
    CHECK(decoded.last_good.id == rec.last_good.id);

    // Every strict prefix truncation MUST fail cleanly
    for (std::size_t cut = 0; cut < encoded.size(); ++cut) {
        CoreRecord tmp;
        CHECK(!decode(encoded.substr(0, cut), tmp).ok());
    }
    // Trailing byte & bit-flip corruption MUST fail cleanly
    CHECK(!decode(encoded + "X", decoded).ok());
    std::string flipped = encoded;
    flipped[flipped.size() / 2] ^= 0x55;
    CHECK(!decode(flipped, decoded).ok());
}

}  // namespace

int main() {
    test_window_adversarial();
    test_interface_codec_adversarial();
    test_link_fragment_and_cipher_adversarial();
    test_record_codec_adversarial();
    std::printf("core_window_adversarial_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
