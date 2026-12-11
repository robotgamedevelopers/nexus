#include "ui_reconciler.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace nexus::ui_kit {

namespace {

inline constexpr char kHandoverMagic[8] = {'N', 'X', 'U', 'I', 'H', '1', '\0', '\0'};
inline constexpr uint32_t kHandoverVersion = 1u;

void append_u8(std::vector<uint8_t>& out, uint8_t v) {
    out.push_back(v);
}

void append_u32_le(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void append_f32_le(std::vector<uint8_t>& out, float f) {
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    append_u32_le(out, bits);
}

void append_str(std::vector<uint8_t>& out, std::string_view s) {
    append_u32_le(out, static_cast<uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

bool read_u8(const uint8_t* data, size_t len, size_t& pos, uint8_t& out) noexcept {
    if (pos >= len) {
        return false;
    }
    out = data[pos++];
    return true;
}

bool read_u32_le_Checked(const uint8_t* data, size_t len, size_t& pos, uint32_t& out) noexcept {
    if (len - pos < 4u) {
        return false;
    }
    out = static_cast<uint32_t>(data[pos]) |
          (static_cast<uint32_t>(data[pos + 1]) << 8) |
          (static_cast<uint32_t>(data[pos + 2]) << 16) |
          (static_cast<uint32_t>(data[pos + 3]) << 24);
    pos += 4u;
    return true;
}

bool read_f32_le_Checked(const uint8_t* data, size_t len, size_t& pos, float& out) noexcept {
    uint32_t bits = 0;
    if (!read_u32_le_Checked(data, len, pos, bits)) {
        return false;
    }
    std::memcpy(&out, &bits, sizeof(out));
    return std::isfinite(out);
}

bool read_str_checked(const uint8_t* data, size_t len, size_t& pos, std::string& out) {
    uint32_t slen = 0;
    if (!read_u32_le_Checked(data, len, pos, slen) || slen > (len - pos)) {
        return false;
    }
    out.assign(reinterpret_cast<const char*>(data + pos), slen);
    pos += slen;
    return true;
}

void skip_ws(std::string_view s, size_t& pos) noexcept {
    while (pos < s.size()) {
        const char c = s[pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            ++pos;
        } else {
            break;
        }
    }
}

bool parse_hex4(std::string_view s, size_t pos, uint32_t& out) noexcept {
    if (pos + 4 > s.size()) return false;
    uint32_t v = 0;
    for (size_t i = 0; i < 4; ++i) {
        const char ch = s[pos + i];
        uint32_t d = 0;
        if (ch >= '0' && ch <= '9') d = static_cast<uint32_t>(ch - '0');
        else if (ch >= 'a' && ch <= 'f') d = 10u + static_cast<uint32_t>(ch - 'a');
        else if (ch >= 'A' && ch <= 'F') d = 10u + static_cast<uint32_t>(ch - 'A');
        else return false;
        v = (v << 4) | d;
    }
    out = v;
    return true;
}

bool consume_utf8_char(std::string_view s, size_t& pos) noexcept {
    if (pos >= s.size()) return false;
    const unsigned char c = static_cast<unsigned char>(s[pos]);
    if (c < 0x80u) {
        ++pos;
        return true;
    }
    size_t len = 0;
    uint32_t cp = 0;
    uint32_t min_cp = 0;
    if ((c & 0xE0u) == 0xC0u) {
        len = 2;
        cp = c & 0x1Fu;
        min_cp = 0x80u;
    } else if ((c & 0xF0u) == 0xE0u) {
        len = 3;
        cp = c & 0x0Fu;
        min_cp = 0x800u;
    } else if ((c & 0xF8u) == 0xF0u) {
        len = 4;
        cp = c & 0x07u;
        min_cp = 0x10000u;
    } else {
        return false;
    }
    if (pos + len > s.size()) return false;
    for (size_t k = 1; k < len; ++k) {
        const unsigned char b = static_cast<unsigned char>(s[pos + k]);
        if ((b & 0xC0u) != 0x80u) return false;
        cp = (cp << 6) | (b & 0x3Fu);
    }
    if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        return false;
    }
    pos += len;
    return true;
}

bool read_json_key_view(std::string_view s, size_t& pos, std::string_view& out_key) noexcept {
    skip_ws(s, pos);
    if (pos >= s.size() || s[pos] != '"') {
        return false;
    }
    ++pos;
    const size_t start = pos;
    while (pos < s.size()) {
        const unsigned char uc = static_cast<unsigned char>(s[pos]);
        if (uc < 0x20u) {
            return false;
        }
        if (uc == '"') {
            out_key = s.substr(start, pos - start);
            ++pos;
            return true;
        }
        if (uc == '\\') {
            if (pos + 1 >= s.size()) {
                return false;
            }
            const char esc = s[pos + 1];
            pos += 2;
            switch (esc) {
            case '"':
            case '\\':
            case '/':
            case 'b':
            case 'f':
            case 'n':
            case 'r':
            case 't':
                break;
            case 'u': {
                uint32_t u1 = 0;
                if (!parse_hex4(s, pos, u1)) return false;
                pos += 4;
                if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                    if (pos + 6 > s.size() || s[pos] != '\\' || s[pos + 1] != 'u') return false;
                    uint32_t u2 = 0;
                    if (!parse_hex4(s, pos + 2, u2) || u2 < 0xDC00u || u2 > 0xDFFFu) return false;
                    pos += 6;
                } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                    return false;
                }
                break;
            }
            default:
                return false;
            }
            continue;
        }
        if (uc >= 0x80u) {
            if (!consume_utf8_char(s, pos)) {
                return false;
            }
            continue;
        }
        ++pos;
    }
    return false;
}

void append_utf8_cp(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

bool decode_json_string_content(std::string_view raw, std::string& out) {
    out.clear();
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size();) {
        const unsigned char uc = static_cast<unsigned char>(raw[i]);
        if (uc < 0x20u) return false;
        if (uc != '\\') {
            if (uc < 0x80u) {
                out.push_back(static_cast<char>(uc));
                ++i;
            } else {
                const size_t seq_start = i;
                if (!consume_utf8_char(raw, i)) return false;
                out.append(raw.data() + seq_start, i - seq_start);
            }
            continue;
        }
        if (i + 1 >= raw.size()) return false;
        const char esc = raw[i + 1];
        i += 2;
        switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        case 'u': {
            uint32_t u1 = 0;
            if (!parse_hex4(raw, i, u1)) return false;
            i += 4;
            uint32_t cp = u1;
            if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                if (i + 6 > raw.size() || raw[i] != '\\' || raw[i + 1] != 'u') return false;
                uint32_t u2 = 0;
                if (!parse_hex4(raw, i + 2, u2) || u2 < 0xDC00u || u2 > 0xDFFFu) return false;
                i += 6;
                cp = 0x10000u + (((u1 - 0xD800u) << 10) | (u2 - 0xDC00u));
            } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                return false;
            }
            append_utf8_cp(out, cp);
            break;
        }
        default:
            return false;
        }
    }
    return true;
}

bool is_digit_ascii(char ch) noexcept {
    return ch >= '0' && ch <= '9';
}

bool is_valid_json_scalar(std::string_view slice) {
    if (slice == "true" || slice == "false" || slice == "null") {
        return true;
    }
    if (slice.empty()) {
        return false;
    }
    size_t i = 0;
    if (slice[i] == '-') {
        ++i;
    }
    if (i >= slice.size() || !is_digit_ascii(slice[i])) {
        return false;
    }
    if (slice[i] == '0') {
        ++i;
        if (i < slice.size() && is_digit_ascii(slice[i])) {
            return false;
        }
    } else {
        while (i < slice.size() && is_digit_ascii(slice[i])) {
            ++i;
        }
    }
    if (i < slice.size() && slice[i] == '.') {
        ++i;
        if (i >= slice.size() || !is_digit_ascii(slice[i])) {
            return false;
        }
        while (i < slice.size() && is_digit_ascii(slice[i])) {
            ++i;
        }
    }
    if (i < slice.size() && (slice[i] == 'e' || slice[i] == 'E')) {
        ++i;
        if (i < slice.size() && (slice[i] == '+' || slice[i] == '-')) {
            ++i;
        }
        if (i >= slice.size() || !is_digit_ascii(slice[i])) {
            return false;
        }
        while (i < slice.size() && is_digit_ascii(slice[i])) {
            ++i;
        }
    }
    if (i != slice.size()) {
        return false;
    }
    const std::string copy(slice);
    errno = 0;
    char* endp = nullptr;
    const double d = std::strtod(copy.c_str(), &endp);
    return endp == copy.c_str() + copy.size() && std::isfinite(d);
}

bool read_json_value_slice(std::string_view s, size_t& pos, std::string_view& out_slice) {
    skip_ws(s, pos);
    if (pos >= s.size()) {
        return false;
    }
    const size_t start = pos;
    const char c = s[pos];
    if (c == '"') {
        std::string_view dummy;
        if (!read_json_key_view(s, pos, dummy)) {
            return false;
        }
        out_slice = s.substr(start, pos - start);
        return true;
    }
    if (c == '{' || c == '[') {
        constexpr size_t kMaxSliceDepth = 64;
        char close_stack[kMaxSliceDepth]{};
        size_t depth = 0;
        while (pos < s.size()) {
            const char ch = s[pos++];
            if (ch == '"') {
                --pos;
                std::string_view dummy;
                if (!read_json_key_view(s, pos, dummy)) {
                    return false;
                }
            } else if (ch == '{' || ch == '[') {
                if (depth >= kMaxSliceDepth) {
                    return false;
                }
                close_stack[depth++] = (ch == '{') ? '}' : ']';
            } else if (ch == '}' || ch == ']') {
                if (depth == 0 || close_stack[depth - 1] != ch) {
                    return false;
                }
                --depth;
                if (depth == 0) {
                    out_slice = s.substr(start, pos - start);
                    return true;
                }
            }
        }
        return false;
    }
    while (pos < s.size()) {
        const char ch = s[pos];
        if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
            break;
        }
        ++pos;
    }
    out_slice = s.substr(start, pos - start);
    return is_valid_json_scalar(out_slice);
}

} // namespace

uint32_t crc32c_compute(const uint8_t* data, size_t len) noexcept {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            const uint32_t mask = (crc & 1u) ? 0x82F63B78u : 0u;
            crc = (crc >> 1) ^ mask;
        }
    }
    return ~crc;
}

const KeyedWidgetState* UiLocalStateMap::find(std::string_view key) const noexcept {
    if (key.empty()) {
        return nullptr;
    }
    auto it = states_.find(key);
    if (it == states_.end()) {
        return nullptr;
    }
    return &it->second;
}

KeyedWidgetState& UiLocalStateMap::get_or_create(std::string_view key) {
    auto it = states_.find(key);
    if (it != states_.end()) {
        return it->second;
    }
    auto inserted = states_.emplace(std::string(key), KeyedWidgetState{});
    return inserted.first->second;
}

void UiLocalStateMap::set_draft(
    std::string_view key,
    std::string_view text,
    uint32_t caret,
    uint32_t sel_start,
    uint32_t sel_end) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.has_draft = true;
    st.draft_text.assign(text.data(), text.size());
    const uint32_t max_pos = static_cast<uint32_t>(st.draft_text.size());
    st.caret_pos = std::min(caret, max_pos);
    st.sel_start = std::min(sel_start, max_pos);
    st.sel_end = std::min(sel_end, max_pos);
}

void UiLocalStateMap::set_scroll(std::string_view key, float y) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.scroll_offset_y = std::max(0.0f, y);
}

void UiLocalStateMap::set_split_ratio(
    std::string_view key,
    float ratio,
    float min_ratio,
    float max_ratio) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.split_ratio = std::clamp(ratio, min_ratio, max_ratio);
}

void UiLocalStateMap::set_sort(std::string_view key, std::string_view col, bool desc) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.has_sort = true;
    st.sort_column.assign(col.data(), col.size());
    st.sort_descending = desc;
}

void UiLocalStateMap::set_filter(std::string_view key, std::string_view text) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.filter_text.assign(text.data(), text.size());
}

void UiLocalStateMap::set_selected(std::string_view key, std::string_view selected) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.selected_key.assign(selected.data(), selected.size());
}

void UiLocalStateMap::set_active_tab(std::string_view key, std::string_view tab_key) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.active_tab_key.assign(tab_key.data(), tab_key.size());
}

void UiLocalStateMap::set_expanded(std::string_view key, bool expanded) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.has_expanded = true;
    st.expanded = expanded;
}

void UiLocalStateMap::set_checked(std::string_view key, bool checked) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.has_checked = true;
    st.checked = checked;
}

void UiLocalStateMap::set_custom_json(std::string_view key, std::string_view json_val) {
    if (key.empty()) return;
    KeyedWidgetState& st = get_or_create(key);
    st.custom_json.assign(json_val.data(), json_val.size());
}

void UiLocalStateMap::set_focused_key(std::string_view key) {
    focused_key_.assign(key.data(), key.size());
}

void UiLocalStateMap::seed_defaults_if_missing(std::string_view local_defaults_json) {
    if (local_defaults_json.empty()) {
        return;
    }
    size_t pos = 0;
    skip_ws(local_defaults_json, pos);
    if (pos >= local_defaults_json.size() || local_defaults_json[pos] != '{') {
        return;
    }
    ++pos;
    skip_ws(local_defaults_json, pos);
    while (pos < local_defaults_json.size() && local_defaults_json[pos] != '}') {
        std::string_view key;
        if (!read_json_key_view(local_defaults_json, pos, key)) {
            return;
        }
        skip_ws(local_defaults_json, pos);
        if (pos >= local_defaults_json.size() || local_defaults_json[pos] != ':') {
            return;
        }
        ++pos;
        std::string_view raw_val;
        if (!read_json_value_slice(local_defaults_json, pos, raw_val)) {
            return;
        }
        std::string decoded_key;
        std::string_view lookup_key = key;
        if (key.find('\\') != std::string_view::npos) {
            if (!decode_json_string_content(key, decoded_key)) {
                return;
            }
            lookup_key = decoded_key;
        }
        // Zero allocation when an unescaped key is already present in steady state.
        if (!lookup_key.empty() && states_.find(lookup_key) == states_.end()) {
            KeyedWidgetState st{};
            st.custom_json.assign(raw_val.data(), raw_val.size());
            if (raw_val.size() >= 2 && raw_val.front() == '"' && raw_val.back() == '"') {
                if (!decode_json_string_content(raw_val.substr(1, raw_val.size() - 2), st.filter_text)) {
                    return;
                }
            }
            states_.emplace(std::string(lookup_key), std::move(st));
        }
        skip_ws(local_defaults_json, pos);
        if (pos < local_defaults_json.size() && local_defaults_json[pos] == ',') {
            ++pos;
            skip_ws(local_defaults_json, pos);
        } else {
            break;
        }
    }
}

void UiLocalStateMap::clear() noexcept {
    states_.clear();
    focused_key_.clear();
}

std::vector<uint8_t> UiLocalStateMap::save_handover() const {
    std::vector<uint8_t> out;
    out.reserve(64 + states_.size() * 96);
    out.insert(out.end(), kHandoverMagic, kHandoverMagic + 8);
    append_u32_le(out, kHandoverVersion);
    append_str(out, focused_key_);
    append_u32_le(out, static_cast<uint32_t>(states_.size()));
    for (const auto& [k, st] : states_) {
        append_str(out, k);
        append_f32_le(out, st.scroll_offset_y);
        append_f32_le(out, st.split_ratio);
        append_u8(out, st.has_draft ? 1u : 0u);
        append_str(out, st.draft_text);
        append_u32_le(out, st.caret_pos);
        append_u32_le(out, st.sel_start);
        append_u32_le(out, st.sel_end);
        append_u8(out, st.has_sort ? 1u : 0u);
        append_str(out, st.sort_column);
        append_u8(out, st.sort_descending ? 1u : 0u);
        append_str(out, st.filter_text);
        append_str(out, st.selected_key);
        append_str(out, st.active_tab_key);
        append_u8(out, st.has_expanded ? 1u : 0u);
        append_u8(out, st.expanded ? 1u : 0u);
        append_u8(out, st.has_checked ? 1u : 0u);
        append_u8(out, st.checked ? 1u : 0u);
        append_str(out, st.custom_json);
    }
    const uint32_t crc = crc32c_compute(out.data(), out.size());
    append_u32_le(out, crc);
    return out;
}

bool UiLocalStateMap::restore_handover(const std::vector<uint8_t>& blob, std::string& out_error) {
    out_error.clear();
    if (blob.size() < 20u) {
        out_error = "handover blob too short";
        return false;
    }
    if (std::memcmp(blob.data(), kHandoverMagic, 8u) != 0) {
        out_error = "invalid handover magic";
        return false;
    }
    const size_t payload_len = blob.size() - 4u;
    const uint32_t expected_crc = static_cast<uint32_t>(blob[payload_len]) |
                                  (static_cast<uint32_t>(blob[payload_len + 1]) << 8) |
                                  (static_cast<uint32_t>(blob[payload_len + 2]) << 16) |
                                  (static_cast<uint32_t>(blob[payload_len + 3]) << 24);
    const uint32_t actual_crc = crc32c_compute(blob.data(), payload_len);
    if (actual_crc != expected_crc) {
        out_error = "handover CRC-32C mismatch";
        return false;
    }

    size_t pos = 8u;
    uint32_t version = 0;
    if (!read_u32_le_Checked(blob.data(), payload_len, pos, version) || version != kHandoverVersion) {
        out_error = "unsupported handover version";
        return false;
    }
    std::string next_focused;
    if (!read_str_checked(blob.data(), payload_len, pos, next_focused)) {
        out_error = "handover truncated focused_key";
        return false;
    }
    uint32_t count = 0;
    if (!read_u32_le_Checked(blob.data(), payload_len, pos, count)) {
        out_error = "handover truncated entry count";
        return false;
    }

    std::map<std::string, KeyedWidgetState, std::less<>> next_states;
    for (uint32_t i = 0; i < count; ++i) {
        std::string k;
        KeyedWidgetState st{};
        uint8_t b = 0;
        if (!read_str_checked(blob.data(), payload_len, pos, k) ||
            !read_f32_le_Checked(blob.data(), payload_len, pos, st.scroll_offset_y) ||
            !read_f32_le_Checked(blob.data(), payload_len, pos, st.split_ratio) ||
            !read_u8(blob.data(), payload_len, pos, b)) {
            out_error = "handover truncated widget header";
            return false;
        }
        st.has_draft = b != 0;
        if (!read_str_checked(blob.data(), payload_len, pos, st.draft_text) ||
            !read_u32_le_Checked(blob.data(), payload_len, pos, st.caret_pos) ||
            !read_u32_le_Checked(blob.data(), payload_len, pos, st.sel_start) ||
            !read_u32_le_Checked(blob.data(), payload_len, pos, st.sel_end) ||
            !read_u8(blob.data(), payload_len, pos, b)) {
            out_error = "handover truncated draft";
            return false;
        }
        st.has_sort = b != 0;
        if (!read_str_checked(blob.data(), payload_len, pos, st.sort_column) ||
            !read_u8(blob.data(), payload_len, pos, b)) {
            out_error = "handover truncated sort";
            return false;
        }
        st.sort_descending = b != 0;
        if (!read_str_checked(blob.data(), payload_len, pos, st.filter_text) ||
            !read_str_checked(blob.data(), payload_len, pos, st.selected_key) ||
            !read_str_checked(blob.data(), payload_len, pos, st.active_tab_key) ||
            !read_u8(blob.data(), payload_len, pos, b)) {
            out_error = "handover truncated selection";
            return false;
        }
        st.has_expanded = b != 0;
        if (!read_u8(blob.data(), payload_len, pos, b)) {
            out_error = "handover truncated expanded";
            return false;
        }
        st.expanded = b != 0;
        if (!read_u8(blob.data(), payload_len, pos, b)) {
            out_error = "handover truncated has_checked";
            return false;
        }
        st.has_checked = b != 0;
        if (!read_u8(blob.data(), payload_len, pos, b)) {
            out_error = "handover truncated checked";
            return false;
        }
        st.checked = b != 0;
        if (!read_str_checked(blob.data(), payload_len, pos, st.custom_json)) {
            out_error = "handover truncated custom_json";
            return false;
        }
        next_states.emplace(std::move(k), std::move(st));
    }

    if (pos != payload_len) {
        out_error = "handover trailing garbage bytes";
        return false;
    }

    states_ = std::move(next_states);
    focused_key_ = std::move(next_focused);
    return true;
}

void UiReconciler::reconcile(
    const UiNodeArena& arena,
    UiLocalStateMap& local_state,
    float viewport_height_px) {
    rendered_.clear();
    if (!arena.valid()) {
        return;
    }
    local_state.seed_defaults_if_missing(arena.local_defaults_json());

    const auto& nodes = arena.nodes();
    if (rendered_.capacity() < nodes.size()) {
        rendered_.reserve(nodes.size());
    }
    rendered_.resize(nodes.size());

    for (size_t i = 0; i < nodes.size(); ++i) {
        const UiNode& src = nodes[i];
        ReconciledNode& dst = rendered_[i];
        dst.node_idx = static_cast<uint32_t>(i);
        dst.kind = src.kind;
        dst.tone = src.tone;
        dst.flags = src.flags;
        dst.key = arena.str(src.key_str);
        dst.label = arena.str(src.label_str);
        dst.value = arena.str(src.value_str);
        dst.scroll_offset_y = 0.0f;
        dst.split_ratio = (src.kind == WidgetKind::Split && src.metric_a > 0.0f) ? src.metric_a : 0.5f;
        dst.open_or_checked = src.has_flag(kNodeFlagOpenOrChecked);
        dst.visible_row_start = 0;
        dst.visible_row_end = src.child_count;
        dst.caret_pos = 0;
        dst.sel_start = 0;
        dst.sel_end = 0;
        dst.filter_text = std::string_view{};
        dst.active_tab_key = dst.value;
        dst.selected_key = std::string_view{};
        dst.sort_column = std::string_view{};
        dst.sort_descending = false;

        if (!dst.key.empty()) {
            if (const KeyedWidgetState* st = local_state.find(dst.key)) {
                dst.scroll_offset_y = st->scroll_offset_y;
                if (src.kind == WidgetKind::Split && st->split_ratio >= 0.0f) {
                    dst.split_ratio = st->split_ratio;
                }
                if (st->has_draft &&
                    (src.kind == WidgetKind::Composer ||
                     src.kind == WidgetKind::TextInput ||
                     src.kind == WidgetKind::SearchInput)) {
                    dst.value = st->draft_text;
                    dst.caret_pos = st->caret_pos;
                    dst.sel_start = st->sel_start;
                    dst.sel_end = st->sel_end;
                }
                if (!st->filter_text.empty()) {
                    dst.filter_text = st->filter_text;
                    if (src.kind == WidgetKind::SearchInput && !st->has_draft) {
                        dst.value = st->filter_text;
                    }
                }
                if (!st->selected_key.empty()) {
                    dst.selected_key = st->selected_key;
                    if ((src.kind == WidgetKind::Select || src.kind == WidgetKind::Segmented) &&
                        !st->has_draft) {
                        dst.value = st->selected_key;
                    }
                }
                if (!st->active_tab_key.empty() && src.kind == WidgetKind::Tabs) {
                    dst.active_tab_key = st->active_tab_key;
                    dst.value = st->active_tab_key;
                }
                if (st->has_expanded &&
                    (src.kind == WidgetKind::Collapsible || src.kind == WidgetKind::Modal)) {
                    dst.open_or_checked = st->expanded;
                }
                if (st->has_checked && src.kind == WidgetKind::Toggle) {
                    dst.open_or_checked = st->checked;
                }
                if (st->has_sort && src.kind == WidgetKind::DataTable) {
                    dst.sort_column = st->sort_column;
                    dst.sort_descending = st->sort_descending;
                }
            }
        }

        // Virtualized row window calculation for 10,000+ row scroll / table containers.
        if (src.kind == WidgetKind::Scroll || src.kind == WidgetKind::DataTable) {
            const float row_h = (src.metric_a > 1.0f) ? src.metric_a : 28.0f;
            const uint32_t first_row = static_cast<uint32_t>(std::max(0.0f, dst.scroll_offset_y) / row_h);
            const uint32_t visible_rows = static_cast<uint32_t>(std::ceil(std::max(row_h, viewport_height_px) / row_h)) + 2u;
            dst.visible_row_start = first_row;
            dst.visible_row_end = first_row + visible_rows;
        }
    }
}

const ReconciledNode* UiReconciler::find_by_key(std::string_view key) const noexcept {
    if (key.empty()) {
        return nullptr;
    }
    for (const ReconciledNode& n : rendered_) {
        if (n.key == key) {
            return &n;
        }
    }
    return nullptr;
}

UiPanelRuntime::UiPanelRuntime(std::string panel_id, std::string module_name, std::string fn_name)
    : panel_id_(std::move(panel_id)),
      module_name_(std::move(module_name)),
      fn_name_(std::move(fn_name)) {
    banner_.panel_id = panel_id_;
}

} // namespace nexus::ui_kit
