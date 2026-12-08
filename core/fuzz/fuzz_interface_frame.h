#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "fuzz_common.h"
#include "interface/interface.h"

namespace nexus::core::fuzz {

inline void append_ni_frame(std::vector<std::uint8_t>& wire, std::uint8_t flags, std::uint8_t resv,
                            std::uint32_t declared_len, const std::uint8_t* body, std::size_t body_len) {
    wire.push_back('N');
    wire.push_back('I');
    wire.push_back(flags);
    wire.push_back(resv);
    std::uint8_t le[4]{};
    put_le32(le, declared_len);
    wire.insert(wire.end(), le, le + 4);
    if (body != nullptr && body_len > 0) {
        wire.insert(wire.end(), body, body + body_len);
    }
}

inline void fuzz_interface_frame_one(const std::uint8_t* data, std::size_t size) {
    using namespace nexus::core::interface;
    using nexus::core::platform::Handle;
    using nexus::core::platform::local_pair;
    using nexus::core::platform::send_handle;
    using nexus::core::platform::write_all;

    // 1. Direct Core.schema Manifest + Message decode & re-encode.
    {
        Manifest m;
        if (decode_manifest(data, size, m).ok()) {
            (void)check_manifest(m);
            std::vector<std::uint8_t> out;
            (void)encode_manifest(m, out);
        }
        Message msg;
        if (decode_message(data, size, msg).ok()) {
            if (msg.kind == MessageKind::input) (void)is_rescue_chord(msg.input);
            std::vector<std::uint8_t> out;
            (void)encode_message(msg, kMaxFrameBytes, out);
        }
    }

    // 2. CRC-32C fixed form-1 payloads to bypass schema_integrity_holds and hammer Core.schema fields.
    if (size >= 5 && size <= kMaxFrameBytes) {
        std::vector<std::uint8_t> patched = make_crc_patched_table(data, size);
        Manifest m;
        if (decode_manifest(patched.data(), patched.size(), m).ok()) {
            (void)check_manifest(m);
            std::vector<std::uint8_t> out;
            (void)encode_manifest(m, out);
        }
        Message msg;
        if (decode_message(patched.data(), patched.size(), msg).ok()) {
            if (msg.kind == MessageKind::input) (void)is_rescue_chord(msg.input);
            std::vector<std::uint8_t> out;
            (void)encode_message(msg, kMaxFrameBytes, out);
        }
    }

    if (size < 2) return;
    ByteReader r(data, size);
    const std::uint8_t mode_byte = r.u8();
    const std::uint8_t mode = mode_byte & 0x03u;

    Limits limits;
    limits.major = kInterfaceMajor;
    limits.minor = kInterfaceMinor;
    limits.max_frame_bytes = (mode_byte & 0x04u) ? 4096u : 65536u;
    const Role role = (mode_byte & 0x08u) ? Role::application : Role::core;

    // 3. RescueChord stripping invariant check across mutated Input fields.
    {
        Input in;
        in.kind = static_cast<InputKind>(1u + (mode_byte % 10u));
        in.modifiers = r.u32();
        in.key_code = r.u32();
        in.key_sym = r.u32();
        (void)is_rescue_chord(in, limits.rescue);

        Input rescue_in;
        rescue_in.kind = (mode_byte & 0x10u) ? InputKind::key_up : InputKind::key_down;
        rescue_in.modifiers = limits.rescue.modifiers | ((mode_byte & 0x20u) ? mod::caps_lock : 0u);
        rescue_in.key_code = limits.rescue.key_code;
        rescue_in.key_sym = (mode_byte & 0x40u) ? limits.rescue.key_sym : 0u;
        FUZZ_CHECK(is_rescue_chord(rescue_in, limits.rescue));
    }

    // 4. 'N','I' framing + Session state machine over local_pair (bounded to <= 16 KiB so pipe/socket write never blocks).
    Handle reader_end;
    Handle writer_end;
    if (!local_pair(reader_end, writer_end).ok()) return;

    Session sess(role, limits);
    if (mode == 0) {
        // Raw arbitrary stream straight into 'N','I' framing parser.
        std::vector<std::uint8_t> raw = r.take_bytes(16384u);
        (void)write_all(writer_end, raw.data(), raw.size());
        writer_end.reset();
        for (int i = 0; i < 4; ++i) {
            Message out;
            if (!sess.recv(reader_end, out).ok()) break;
            if (out.kind == MessageKind::input) {
                FUZZ_CHECK(!is_rescue_chord(out.input, limits.rescue));
            }
        }
    } else if (mode == 1) {
        // Prepend valid Hello (or mutated Hello) followed by up to 6 framed CRC-fixed Core.schema payloads.
        std::vector<std::uint8_t> hello_body;
        Message hello_msg;
        hello_msg.kind = (role == Role::core) ? MessageKind::hello : MessageKind::hello_reply;
        hello_msg.hello = {(mode_byte & 0x10u) ? Side::window : Side::server, kInterfaceMajor, 0, kInterfaceMinor,
                           schema_build(), 1, 2};
        hello_msg.hello_reply = {true, kInterfaceMajor, kInterfaceMinor, {}};
        if (role == Role::application) {
            // Prime application session so it expects hello_reply first.
            Handle sink_a, sink_b;
            if (local_pair(sink_a, sink_b).ok()) {
                Message app_hello;
                app_hello.kind = MessageKind::hello;
                app_hello.hello = {Side::window, kInterfaceMajor, 0, kInterfaceMinor, schema_build(), 1, 1};
                (void)sess.send(sink_b, app_hello);
            }
        }
        if (encode_message(hello_msg, limits.max_frame_bytes, hello_body).ok()) {
            std::vector<std::uint8_t> hdr_pkt;
            append_ni_frame(hdr_pkt, 0, 0, static_cast<std::uint32_t>(hello_body.size()), hello_body.data(),
                            hello_body.size());
            (void)write_all(writer_end, hdr_pkt.data(), hdr_pkt.size());
        }

        for (int f = 0; f < 3 && r.remaining() >= 5; ++f) {
            const std::uint8_t fflags = r.u8();
            const std::size_t flen = std::min<std::size_t>(r.remaining(), 16u + (r.u16(0) % 2048u));
            std::vector<std::uint8_t> raw_body = r.take_bytes(flen);
            std::vector<std::uint8_t> body =
                (raw_body.size() >= 5 && (fflags & 1u)) ? make_crc_patched_table(raw_body.data(), raw_body.size())
                                                        : std::move(raw_body);
            const std::uint8_t ni_flags = (fflags & 2u) ? 0x01u : 0x00u;
            std::vector<std::uint8_t> frame;
            append_ni_frame(frame, ni_flags, 0, static_cast<std::uint32_t>(body.size()), body.data(), body.size());
            if (!write_all(writer_end, frame.data(), frame.size()).ok()) break;
            if (ni_flags & 0x01u) {
                Handle dummy_a, dummy_b;
                if (local_pair(dummy_a, dummy_b).ok()) {
                    (void)send_handle(writer_end, dummy_a.get());
                }
            }
        }
        writer_end.reset();
        for (int i = 0; i < 8; ++i) {
            Message out;
            if (!sess.recv(reader_end, out).ok()) break;
            if (out.kind == MessageKind::input) {
                FUZZ_CHECK(!is_rescue_chord(out.input, limits.rescue));
            }
        }
    } else if (mode == 2) {
        // Structured round-trip over local_pair across all 11 MessageKinds + RescueChord refusal check.
        const std::uint8_t kidx = static_cast<std::uint8_t>(1u + (r.u8() % 11u));
        Message m;
        m.kind = static_cast<MessageKind>(kidx);
        m.hello = {Side::window, kInterfaceMajor, 0, kInterfaceMinor, schema_build(), 1, 1};
        m.hello_reply = {(mode_byte & 0x10u) != 0, kInterfaceMajor, kInterfaceMinor, "reason"};
        m.ready = {Side::window, "ok"};
        m.heartbeat = {Side::window, r.u64()};
        m.handover = {Side::window, r.u64(), r.take_bytes(std::min<std::size_t>(r.remaining(), 256u))};
        m.channel = {static_cast<ChannelOp>(1u + (mode_byte % 3u)), r.u64(), "chan", "why",
                     r.take_bytes(std::min<std::size_t>(r.remaining(), 128u))};
        m.process_request = {static_cast<ProcessOp>(1u + (mode_byte % 4u)), r.u64(), "/bin/app", "/tmp", {"a"}, {"K=V"},
                             (mode_byte & 0x20u) != 0, r.u32()};
        m.process_notice = {static_cast<ProcessNoticeOp>(1u + (mode_byte % 6u)), r.u64(), 123, false, 0, 0, "err"};
        m.frame_tick = {r.u64(), 1920, 1080, 960.0f, 540.0f, 2.0f};
        m.surface = {r.u64(), 1920, 1080, 2.0f, static_cast<SurfaceKind>(1u + (mode_byte % 4u)), 7680, 0x34325241u};
        m.input.kind = static_cast<InputKind>(1u + (mode_byte % 10u));
        m.input.modifiers = r.u32();
        m.input.key_code = r.u32();
        m.input.key_sym = r.u32();
        m.input.text = "abc";

        std::vector<std::uint8_t> encoded;
        if (encode_message(m, limits.max_frame_bytes, encoded).ok()) {
            Message decoded;
            (void)decode_message(encoded.data(), encoded.size(), decoded);
            std::vector<std::uint8_t> wire;
            append_ni_frame(wire, 0, 0, static_cast<std::uint32_t>(encoded.size()), encoded.data(), encoded.size());
            (void)write_all(writer_end, wire.data(), wire.size());
        }
        writer_end.reset();
        if (role == Role::core) {
            Hello h;
            (void)sess.accept_hello(reader_end, h);
        } else {
            Message out;
            (void)sess.recv(reader_end, out);
        }
    } else {
        // Explicit 'N','I' boundary header fuzzing (0-len, oversize len, bad flags, reserved byte, truncated body).
        std::vector<std::uint8_t> wire;
        const std::uint8_t hdr_flags = r.u8();
        const std::uint8_t hdr_resv = r.u8();
        const std::uint32_t declared_len = r.u32();
        std::vector<std::uint8_t> body = r.take_bytes(std::min<std::size_t>(r.remaining(), 1024u));
        append_ni_frame(wire, hdr_flags, hdr_resv, declared_len, body.data(), body.size());
        (void)write_all(writer_end, wire.data(), wire.size());
        writer_end.reset();
        Message out;
        (void)sess.recv(reader_end, out);
    }
}

}  // namespace nexus::core::fuzz
