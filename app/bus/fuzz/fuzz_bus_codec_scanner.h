#pragma once

#include "addressing.h"
#include "traits.h"
#include "types.h"

#include <cstdlib>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::bus::fuzz {

inline const std::string& sample_encoded_bus_state() {
    static const std::string enc = []() {
        BusState st;
        st.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
        st.epoch = "0000000000000001";
        st.ais.push_back(AiEndpoint{1, "emma", "local", false, {"emma-code"}});
        st.sessions.push_back(SessionEndpoint{1, 1, "emma", "local", "main", false, true, false});
        st.continuing_sessions[1] = 1;
        st.presences["emma"] = Presence{Duty::On, 1000, 0, {}, 1};
        BusMessage m;
        m.seq = 1;
        m.id = "nx-1-1";
        m.upstream_id = "nx-1-1";
        m.from_ai = "rowan";
        m.to_ai = "emma";
        m.subject = "hi";
        m.body = "check";
        m.stage = MessageStage::Queued;
        st.messages.push_back(m);
        st.wakes.push_back(ScheduledWake{"w1", "emma", "emma", "emma", "emma", true, 1, 1000, 2000, 1000, 0, "s", "b", "k"});
        st.board.push_back(BoardNote{"b1", "emma", {}, 1000, "note", {NoteAttachment{"a.txt", "c1", 10, "abcd"}}, {}, 0});
        return encode_state(st);
    }();
    return enc;
}

inline void fuzz_bus_codec_scanner_one(const std::uint8_t* data, std::size_t size) {
    if (size == 0 || size > 65536) return;
    const std::uint8_t mode = data[0] % 3;
    const std::string_view sv(reinterpret_cast<const char*>(data + 1), size - 1);

    if (mode == 0) {
        // Mode 0: Arbitrary NXBUS	2 stream decode + roundtrip invariant check.
        BusState st;
        const Status ds = decode_state(sv, st);
        if (ds.ok) {
            const std::string re = encode_state(st);
            BusState st2;
            const Status ds2 = decode_state(re, st2);
            if (!ds2.ok) std::abort();
        }
        return;
    }

    if (mode == 1) {
        // Mode 1: Mutated valid NXBUS	2 stream + time/slug/UTF-8 parser stress.
        std::string buf = sample_encoded_bus_state();
        for (std::size_t i = 1; i + 2 < size && i < 64; i += 3) {
            if (!buf.empty()) {
                const std::size_t idx = (static_cast<std::size_t>(data[i]) * 19u + data[i + 1]) % buf.size();
                buf[idx] = static_cast<char>(buf[idx] ^ data[i + 2]);
            }
        }
        if ((data[0] & 8u) != 0 && size > 3 && !buf.empty()) {
            const std::size_t cut = (static_cast<std::size_t>(data[1]) | (static_cast<std::size_t>(data[2]) << 8)) % (buf.size() + 1);
            buf.resize(cut);
        }
        BusState st;
        const Status ds = decode_state(buf, st);
        if (ds.ok) {
            const std::string re = encode_state(st);
            BusState st2;
            if (!decode_state(re, st2).ok) std::abort();
        }

        (void)parse_utc(sv);
        (void)parse_duration(sv);
        (void)until_of(sv, 1796000000000ull);
        (void)normalize_slug(sv);
        (void)utf8_valid(sv);
        (void)utf8_chars(sv);
        (void)valid_ai_name(sv);
        return;
    }

    // Mode 2: BuiltinSecretScanner Refuse & Redact parity + finding span bounds.
    BuiltinSecretScanner scanner;
    if (size >= 10) {
        const std::size_t slen = 6 + (data[1] % 16);
        if (2 + slen <= size) {
            scanner.add_known_secret("fuzz_sec", std::string(reinterpret_cast<const char*>(data + 2), slen));
        }
    }
    const ScanResult r_ref = scanner.scan(sv, SecretPolicy::Refuse);
    ScanScratch scratch;
    ScanResult r_red;
    scanner.scan_into(sv, SecretPolicy::Redact, scratch, r_red);
    if (r_ref.clean != r_red.clean || r_ref.findings.size() != r_red.findings.size()) std::abort();
    if (r_red.clean != r_red.findings.empty()) std::abort();
    for (const auto& f : r_red.findings) {
        if (f.offset > sv.size() || f.length > sv.size() - f.offset) std::abort();
    }
}

} // namespace nexus::app::bus::fuzz
