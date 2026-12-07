#include "ui_reconciler.h"

#include <algorithm>
#include <cmath>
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

bool read_json_key_view(std::string_view s, size_t& pos, std::string_view& out_key) noexcept {
    skip_ws(s, pos);
    if (pos >= s.size() || s[pos] != '"') {
        return false;
    }
    ++pos;
    const size_t start = pos;
    while (pos < s.size()) {
        const char c = s[pos];
        if (c == '\\') {
            if (pos + 1 >= s.size()) {
                return false;
            }
            pos += 2;
            continue;
        }
        if (c == '"') {
            out_key = s.substr(start, pos - start);
            ++pos;
            return true;
        }
        ++pos;
    }
    return false;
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
            out.push_back(static_cast<char>(uc));
            ++i;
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

bool read_json_value_slice(std::string_view s, size_t& pos, std::string_view& out_slice) noexcept {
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
        int depth = 0;
        bool in_str = false;
        while (pos < s.size()) {
            const char ch = s[pos++];
            if (in_str) {
                if (ch == '\\' && pos < s.size()) {
                    ++pos;
                } else if (ch == '"') {
                    in_str = false;
                }
            } else {
                if (ch == '"') {
                    in_str = true;
                } else if (ch == '{' || ch == '[') {
                    ++depth;
                } else if (ch == '}' || ch == ']') {
                    --depth;
                    if (depth == 0) {
                        out_slice = s.substr(start, pos - start);
                        return true;
                    }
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
    return !out_slice.empty();
}

bool extract_err_location(std::string_view text, std::string& mod, uint32_t& line, uint32_t& col) {
    // Expect pattern `module:line:col: message` from A13 errors.
    const size_t first = text.find(':');
    if (first == std::string_view::npos || first == 0) {
        return false;
    }
    const size_t second = text.find(':', first + 1);
    if (second == std::string_view::npos) {
        return false;
    }
    const size_t third = text.find(':', second + 1);
    if (third == std::string_view::npos) {
        return false;
    }
    auto parse_u32 = [](std::string_view s, uint32_t& out) -> bool {
        if (s.empty()) return false;
        uint32_t v = 0;
        for (char ch : s) {
            if (ch < '0' || ch > '9') return false;
            v = v * 10u + static_cast<uint32_t>(ch - '0');
        }
        out = v;
        return true;
    };
    uint32_t l = 0;
    uint32_t c = 0;
    if (!parse_u32(text.substr(first + 1, second - first - 1), l) ||
        !parse_u32(text.substr(second + 1, third - second - 1), c)) {
        return false;
    }
    mod.assign(text.data(), first);
    line = l;
    col = c;
    return true;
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

void UiPanelRuntime::reserve_steady_state(
    size_t bytes_cap,
    size_t node_cap,
    size_t prop_cap,
    size_t child_cap,
    size_t string_cap,
    size_t utf8_cap) {
    staging_bytes_.reserve(bytes_cap);
    ctx_scratch_.reserve(1024u);
    err_scratch_.reserve(512u);
    last_good_.reserve_for_steady_state(node_cap, prop_cap, child_cap, string_cap, utf8_cap);
    staging_arena_.reserve_for_steady_state(node_cap, prop_cap, child_cap, string_cap, utf8_cap);
    reconciler_.reserve(node_cap);
}

PanelEvalOutcome UiPanelRuntime::evaluate(
    const nexus::starlark::StarlarkHost& host,
    std::string_view ctx_json,
    const LockedUiPolicy& policy,
    float viewport_height_px,
    std::optional<nexus::starlark::EvalLimits> limits) {
    ++eval_count_;
    ctx_scratch_.assign(ctx_json.data(), ctx_json.size());
    staging_bytes_.clear();

    const nexus::starlark::UiEvalResult res =
        host.eval_ui(module_name_, fn_name_, ctx_scratch_, staging_bytes_, limits);

    PanelEvalOutcome out{};
    out.starlark_steps = res.stats.steps;
    out.duration_us = res.stats.duration_us;

    if (!res.ok) {
        banner_.active = true;
        banner_.last_good_preserved = has_last_good_;
        banner_.panel_id = panel_id_;
        banner_.module = res.err_module.empty() ? module_name_ : res.err_module;
        banner_.line = res.err_line;
        banner_.col = res.err_col;
        banner_.message = res.error;
        out.ok = false;
        out.used_last_good = has_last_good_;
        out.live_revision = live_revision_;
        out.error = res.error;
        return out;
    }

    if (!ingest_encoded_arena(staging_bytes_.data(), staging_bytes_.size(), policy, err_scratch_, viewport_height_px)) {
        banner_.active = true;
        banner_.last_good_preserved = has_last_good_;
        banner_.panel_id = panel_id_;
        banner_.module = module_name_;
        banner_.line = 1u;
        banner_.col = 1u;
        banner_.message = err_scratch_;
        out.ok = false;
        out.used_last_good = has_last_good_;
        out.live_revision = live_revision_;
        out.error = err_scratch_;
        return out;
    }

    out.ok = true;
    out.used_last_good = false;
    out.live_revision = live_revision_;
    return out;
}

bool UiPanelRuntime::ingest_encoded_arena(
    const uint8_t* data,
    size_t len,
    const LockedUiPolicy& policy,
    std::string& out_error,
    float viewport_height_px) {
    if (!staging_arena_.decode_from(data, len, out_error)) {
        return false;
    }
    if (!staging_arena_.validate_policy(policy, out_error)) {
        return false;
    }
    std::swap(last_good_, staging_arena_);
    has_last_good_ = true;
    ++live_revision_;
    banner_.active = false;
    banner_.last_good_preserved = false;
    banner_.message.clear();
    reconciler_.reconcile(last_good_, local_state_, viewport_height_px);
    return true;
}

void UiPanelRuntime::record_compile_failure(
    std::string_view error,
    std::string_view module,
    uint32_t line,
    uint32_t col) {
    banner_.active = true;
    banner_.last_good_preserved = has_last_good_;
    banner_.panel_id = panel_id_;
    banner_.message.assign(error.data(), error.size());
    if (!module.empty()) {
        banner_.module.assign(module.data(), module.size());
        banner_.line = line;
        banner_.col = col;
    } else if (!extract_err_location(error, banner_.module, banner_.line, banner_.col)) {
        banner_.module = module_name_;
        banner_.line = 1u;
        banner_.col = 1u;
    }
}

bool UiPanelRuntime::should_wake_on_store_write(std::string_view mutated_key) const noexcept {
    if (!has_last_good_) {
        return true;
    }
    if (banner_.active) {
        return false;
    }
    return last_good_.watches_match(mutated_key);
}

CommandDispatchResult UiPanelRuntime::dispatch_action(
    const nexus::starlark::StarlarkHost& host,
    const UiAction& action,
    const LockedUiPolicy& policy,
    const std::set<std::string, std::less<>>& allowed_capabilities,
    bool confirmed) {
    CommandDispatchResult out{};
    const std::string_view target = last_good_.str(action.target_str);
    const std::string_view payload = last_good_.str(action.payload_str);

    if (action.has_confirm && !confirmed) {
        out.ok = false;
        out.needs_confirmation = true;
        out.error = "action requires confirmation";
        return out;
    }

    out.ok = false;
    out.error = "unknown action intent kind";
    switch (action.kind) {
        case IntentKind::SetLocal: {
            if (target.empty()) {
                out.ok = false;
                out.error = "empty set_local state key";
            } else {
                local_state_.set_custom_json(target, payload.empty() ? "null" : payload);
                reconciler_.reconcile(last_good_, local_state_);
                out.ok = true;
                out.error.clear();
            }
            break;
        }
        case IntentKind::Command: {
            out = dispatch_command(
                host,
                target,
                payload.empty() ? "{}" : payload,
                policy,
                allowed_capabilities,
                confirmed);
            break;
        }
    }
    return out;
}

CommandDispatchResult UiPanelRuntime::dispatch_command(
    const nexus::starlark::StarlarkHost& host,
    std::string_view command_id,
    std::string_view args_json,
    const LockedUiPolicy& policy,
    const std::set<std::string, std::less<>>& allowed_capabilities,
    bool confirmed) {
    CommandDispatchResult out{};
    if (policy.is_command_reserved(command_id)) {
        out.ok = false;
        out.capability_denied = true;
        out.error = "cannot dispatch reserved internal command";
        return out;
    }
    if (!has_last_good_) {
        out.ok = false;
        out.error = "panel has no live surface";
        return out;
    }
    const UiCommand* cmd = last_good_.find_command(command_id);
    if (cmd == nullptr) {
        out.ok = false;
        out.error = "unknown panel command";
        return out;
    }
    const std::string_view shortcut = last_good_.str(cmd->shortcut_str);
    if (policy.is_chord_locked(shortcut)) {
        out.ok = false;
        out.capability_denied = true;
        out.error = "command bound to locked rescue/client chord";
        return out;
    }
    const std::string_view cap = last_good_.str(cmd->capability_str);
    if (!cap.empty() && allowed_capabilities.find(cap) == allowed_capabilities.end()) {
        out.ok = false;
        out.capability_denied = true;
        out.error = "command capability denied by S2 policy";
        return out;
    }
    const std::string_view confirm = last_good_.str(cmd->confirm_str);
    if (!confirm.empty() && !confirmed) {
        out.ok = false;
        out.needs_confirmation = true;
        out.error = "command requires confirmation";
        return out;
    }

    const std::string_view handler = last_good_.str(cmd->handler_str);
    const std::string_view trace_action = last_good_.str(cmd->trace_action_str);
    out.trace_action.assign(trace_action.data(), trace_action.size());

    std::string wrapped_args = "[";
    wrapped_args.append(args_json.empty() ? "{}" : args_json);
    wrapped_args.push_back(']');

    const nexus::starlark::CallResult call_res =
        host.call(module_name_, std::string(handler), wrapped_args);
    out.ok = call_res.ok;
    out.handler_result_json = call_res.result_json;
    out.error = call_res.error;
    return out;
}

} // namespace nexus::ui_kit
