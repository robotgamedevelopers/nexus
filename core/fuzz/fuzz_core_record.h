#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "fuzz_common.h"
#include "record/record.h"

namespace nexus::core::fuzz {

inline std::string make_nxcr_envelope(const std::vector<std::uint8_t>& payload, std::uint16_t major = 1,
                                      std::uint16_t minor = 0) {
    std::string out(16 + payload.size(), '\0');
    auto* p = reinterpret_cast<std::uint8_t*>(out.data());
    std::memcpy(p, "NXCR", 4);
    p[4] = static_cast<std::uint8_t>(major & 0xFFu);
    p[5] = static_cast<std::uint8_t>(major >> 8);
    p[6] = static_cast<std::uint8_t>(minor & 0xFFu);
    p[7] = static_cast<std::uint8_t>(minor >> 8);
    put_le32(p + 8, static_cast<std::uint32_t>(payload.size()));
    put_le32(p + 12, crc32c(p, 12));
    if (!payload.empty()) std::memcpy(p + 16, payload.data(), payload.size());
    return out;
}

inline void exercise_record_mutators(nexus::core::record::CoreRecord rec, const std::uint8_t* data, std::size_t size) {
    using namespace nexus::core::record;
    ByteReader r(data, size);
    const std::uint8_t op = r.u8();

    BuildInfo b1{"1111111111111111", "/opt/nexus/a", 1, 0, 1, 1};
    BuildInfo b2{"2222222222222222", "/opt/nexus/b", 1, 0, 2, 1};
    (void)validate(rec);
    (void)is_shunned(rec, b1.id);
    if (op & 1u) (void)set_last_good(rec, b1);
    if (op & 2u) (void)begin_probation(rec, b2, 100, 200);
    if (op & 4u) (void)commit_probation(rec);
    if (op & 8u) (void)rollback_probation(rec, "fuzz", 300);
    if (op & 16u) (void)shun_build(rec, b2.id, "bad", 400);
    if (op & 32u) (void)unshun_build(rec, b2.id);
    HeldProcess hp{"h1", "worker", "tag", 123, 456, 1, r.take_bytes(32)};
    if (op & 64u) (void)upsert_held(rec, hp);
    if (op & 128u) (void)remove_held(rec, "h1");
    (void)set_handover(rec, r.take_bytes(64));
    std::vector<std::uint8_t> taken;
    (void)take_handover(rec, taken);

    std::string enc;
    if (encode(rec, enc).ok()) {
        CoreRecord roundtrip;
        LoadInfo li;
        FUZZ_CHECK(decode(enc, roundtrip, &li).ok());
    }
}

inline void fuzz_core_record_one(const std::uint8_t* data, std::size_t size) {
    using namespace nexus::core::record;

    // 1. Raw bytes directly to core::record::decode.
    {
        const std::string raw(reinterpret_cast<const char*>(data), size);
        CoreRecord out;
        LoadInfo info;
        if (decode(raw, out, &info).ok()) {
            FUZZ_CHECK(validate_fields(out).ok());
            std::string re;
            if (encode(out, re).ok()) {
                CoreRecord out2;
                FUZZ_CHECK(decode(re, out2).ok());
            }
            exercise_record_mutators(std::move(out), data, size);
        }
    }

    // 2. Valid NXCR header wrapping raw bytes (tests CoreRecordLoadMeasure failure & form checks).
    if (size <= max_record_bytes - 16) {
        std::vector<std::uint8_t> raw_vec(data, data + size);
        const std::string framed = make_nxcr_envelope(raw_vec, 1, 0);
        CoreRecord out;
        LoadInfo info;
        if (decode(framed, out, &info).ok()) {
            FUZZ_CHECK(validate_fields(out).ok());
            exercise_record_mutators(std::move(out), data, size);
        }
    }

    // 3. Valid NXCR header + CRC-32C fixed CoreRecord.schema form-1 payload (deep schema decode + validate()).
    if (size >= 5 && size <= max_record_bytes - 16) {
        std::vector<std::uint8_t> patched = make_crc_patched_table(data, size);
        const std::uint16_t minor = static_cast<std::uint16_t>(data[1] & 0x03u);
        const std::string framed = make_nxcr_envelope(patched, 1, minor);
        CoreRecord out;
        LoadInfo info;
        if (decode(framed, out, &info).ok()) {
            FUZZ_CHECK(validate_fields(out).ok());
            std::string re;
            if (encode(out, re).ok()) {
                CoreRecord out2;
                FUZZ_CHECK(decode(re, out2).ok());
            }
            exercise_record_mutators(std::move(out), data, size);
        }
    }

    // 4. core::record::parse_config on raw text and valid-key prefixed text.
    {
        const std::string text(reinterpret_cast<const char*>(data), size);
        Config cfg;
        (void)parse_config(text, "fuzz/config", cfg);

        if (size > 0 && size <= max_config_bytes - 64) {
            std::string prefixed;
            switch (data[0] & 3u) {
                case 0: prefixed = "first_start_deadline_ms "; break;
                case 1: prefixed = "first_start_poll_ms "; break;
                case 2: prefixed = "probation_ms "; break;
                default: prefixed = "rescue_cli_path "; break;
            }
            prefixed.append(reinterpret_cast<const char*>(data + 1), size - 1);
            Config cfg2;
            (void)parse_config(prefixed, "fuzz/config2", cfg2);
        }
    }
}

}  // namespace nexus::core::fuzz
