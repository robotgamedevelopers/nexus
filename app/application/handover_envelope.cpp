#include "handover_envelope.h"

#include <cmath>
#include <cstring>

namespace nexus::app::application {
namespace {

constexpr std::uint32_t kHandoverMagic = 0x4857584Eu; // "NXWH" LE
constexpr std::uint32_t kHandoverVersion = 1u;
constexpr std::size_t kMaxHandoverBytes = 8u * 1024u * 1024u;

std::uint32_t compute_crc32(const std::uint8_t* data, std::size_t len) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            const std::uint32_t mask = static_cast<std::uint32_t>(-static_cast<std::int32_t>(crc & 1u));
            crc = (crc >> 1u) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void put_u8(std::vector<std::uint8_t>& b, std::uint8_t v) { b.push_back(v); }
void put_u32(std::vector<std::uint8_t>& b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu));
}
void put_u64(std::vector<std::uint8_t>& b, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<std::uint8_t>((v >> (i * 8)) & 0xFFu));
}
void put_f32(std::vector<std::uint8_t>& b, float v) {
    std::uint32_t u = 0;
    std::memcpy(&u, &v, sizeof(u));
    put_u32(b, u);
}
void put_bytes(std::vector<std::uint8_t>& b, const std::vector<std::uint8_t>& v) {
    put_u32(b, static_cast<std::uint32_t>(v.size()));
    b.insert(b.end(), v.begin(), v.end());
}
void put_str(std::vector<std::uint8_t>& b, const std::string& s) {
    put_u32(b, static_cast<std::uint32_t>(s.size()));
    b.insert(b.end(), s.begin(), s.end());
}

struct Reader {
    const std::uint8_t* p = nullptr;
    std::size_t rem = 0;

    bool u8(std::uint8_t& out) {
        if (rem < 1) return false;
        out = *p++;
        --rem;
        return true;
    }
    bool u32(std::uint32_t& out) {
        if (rem < 4) return false;
        out = static_cast<std::uint32_t>(p[0]) |
              (static_cast<std::uint32_t>(p[1]) << 8) |
              (static_cast<std::uint32_t>(p[2]) << 16) |
              (static_cast<std::uint32_t>(p[3]) << 24);
        p += 4;
        rem -= 4;
        return true;
    }
    bool u64(std::uint64_t& out) {
        std::uint32_t lo = 0, hi = 0;
        if (!u32(lo) || !u32(hi)) return false;
        out = static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32);
        return true;
    }
    bool f32(float& out) {
        std::uint32_t u = 0;
        if (!u32(u)) return false;
        std::memcpy(&out, &u, sizeof(out));
        return true;
    }
    bool bytes(std::vector<std::uint8_t>& out) {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem || n > kMaxHandoverBytes) return false;
        out.assign(p, p + n);
        p += n;
        rem -= n;
        return true;
    }
    bool str(std::string& out) {
        std::uint32_t n = 0;
        if (!u32(n) || n > rem || n > kMaxHandoverBytes) return false;
        out.assign(reinterpret_cast<const char*>(p), n);
        p += n;
        rem -= n;
        return true;
    }
};

} // namespace

std::vector<std::uint8_t> encode_bridge_handover(const AppWindowBridgeHandover& src) {
    std::vector<std::uint8_t> out;
    out.reserve(256 + src.window_shell_bytes.size() + src.ui_kit_bytes.size());
    put_u32(out, kHandoverMagic);
    put_u32(out, kHandoverVersion);
    put_u64(out, src.generation);
    put_bytes(out, src.window_shell_bytes);
    put_bytes(out, src.ui_kit_bytes);

    put_u32(out, static_cast<std::uint32_t>(src.transcripts.size()));
    for (const auto& [sid, entries] : src.transcripts) {
        put_u64(out, sid);
        put_u32(out, static_cast<std::uint32_t>(entries.size()));
        for (const auto& e : entries) {
            put_u64(out, e.entry_id);
            put_u8(out, static_cast<std::uint8_t>(e.kind));
            put_u8(out, e.closed ? 1u : 0u);
            put_u8(out, e.continues ? 1u : 0u);
            put_u8(out, e.answer ? 1u : 0u);
            put_u8(out, e.from_person ? 1u : 0u);
            put_str(out, e.text);
        }
    }

    put_f32(out, src.views_scroll_y);
    put_str(out, src.views_filter);
    put_str(out, src.views_selected_card);
    put_u8(out, src.overlay_visible ? 1u : 0u);
    put_u8(out, src.overlay_keyed ? 1u : 0u);
    put_f32(out, src.overlay_alpha);
    put_f32(out, src.overlay_zoom);

    put_u32(out, static_cast<std::uint32_t>(src.hide_when_apps_open.size()));
    for (const auto& app : src.hide_when_apps_open) put_str(out, app);

    const std::uint32_t crc = compute_crc32(out.data(), out.size());
    put_u32(out, crc);
    return out;
}

bool decode_bridge_handover(const std::uint8_t* data, std::size_t len, AppWindowBridgeHandover& out) {
    out = AppWindowBridgeHandover{};
    if (!data || len < 16 || len > kMaxHandoverBytes) return false;
    const std::size_t body_len = len - 4;
    Reader crc_r{data + body_len, 4};
    std::uint32_t expected_crc = 0;
    if (!crc_r.u32(expected_crc) || compute_crc32(data, body_len) != expected_crc) return false;

    AppWindowBridgeHandover tmp{};
    Reader r{data, body_len};
    std::uint32_t magic = 0, ver = 0;
    if (!r.u32(magic) || !r.u32(ver) || magic != kHandoverMagic || ver != kHandoverVersion) return false;
    if (!r.u64(tmp.generation) || !r.bytes(tmp.window_shell_bytes) || !r.bytes(tmp.ui_kit_bytes)) return false;

    constexpr std::size_t kMinSessionBytes = 12u; // u64 sid + u32 ecount
    constexpr std::size_t kMinEntryBytes = 17u;   // u64 + 5*u8 + u32 len
    constexpr std::size_t kMaxTotalEntries = 65536u;
    std::uint32_t sess_count = 0;
    if (!r.u32(sess_count) || sess_count > 1024 || static_cast<std::size_t>(sess_count) > r.rem / kMinSessionBytes) {
        return false;
    }
    std::size_t total_entries = 0;
    for (std::uint32_t i = 0; i < sess_count; ++i) {
        std::uint64_t sid = 0;
        std::uint32_t ecount = 0;
        if (!r.u64(sid) || !r.u32(ecount) || ecount > 65536) return false;
        if (static_cast<std::size_t>(ecount) > r.rem / kMinEntryBytes) return false;
        if (ecount > kMaxTotalEntries - total_entries) return false;
        total_entries += ecount;
        std::vector<window::TranscriptEntry> vec;
        vec.reserve(ecount);
        for (std::uint32_t j = 0; j < ecount; ++j) {
            window::TranscriptEntry e{};
            std::uint8_t k = 0, cl = 0, co = 0, an = 0, fp = 0;
            if (!r.u64(e.entry_id) || !r.u8(k) || !r.u8(cl) || !r.u8(co) || !r.u8(an) || !r.u8(fp) || !r.str(e.text)) {
                return false;
            }
            if (k > static_cast<std::uint8_t>(window::TranscriptEntryKind::Bus)) return false;
            e.kind = static_cast<window::TranscriptEntryKind>(k);
            e.closed = cl != 0;
            e.continues = co != 0;
            e.answer = an != 0;
            e.from_person = fp != 0;
            vec.push_back(std::move(e));
        }
        tmp.transcripts.emplace(sid, std::move(vec));
    }

    std::uint8_t vis = 0, keyed = 0;
    if (!r.f32(tmp.views_scroll_y) || !r.str(tmp.views_filter) || !r.str(tmp.views_selected_card)) return false;
    if (!r.u8(vis) || !r.u8(keyed) || !r.f32(tmp.overlay_alpha) || !r.f32(tmp.overlay_zoom)) return false;
    if (!std::isfinite(tmp.views_scroll_y) || !std::isfinite(tmp.overlay_alpha) || !std::isfinite(tmp.overlay_zoom)) {
        return false;
    }
    tmp.overlay_visible = vis != 0;
    tmp.overlay_keyed = keyed != 0;

    std::uint32_t app_n = 0;
    if (!r.u32(app_n) || app_n > 256 || static_cast<std::size_t>(app_n) > r.rem / 4u) return false;
    tmp.hide_when_apps_open.reserve(app_n);
    for (std::uint32_t i = 0; i < app_n; ++i) {
        std::string a;
        if (!r.str(a)) return false;
        tmp.hide_when_apps_open.push_back(std::move(a));
    }
    if (r.rem != 0) return false;
    out = std::move(tmp);
    return true;
}

} // namespace nexus::app::application
