#include "ui_arena.h"

#include <cmath>
#include <cstring>

namespace nexus::ui_kit {

namespace {

[[nodiscard]] inline uint16_t read_u16_le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

[[nodiscard]] inline uint32_t read_u32_le(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

[[nodiscard]] inline uint64_t read_u64_le(const uint8_t* p) noexcept {
    uint64_t out = 0;
    for (int i = 0; i < 8; ++i) {
        out |= static_cast<uint64_t>(p[i]) << (i * 8);
    }
    return out;
}

[[nodiscard]] inline float read_f32_le(const uint8_t* p) noexcept {
    const uint32_t bits = read_u32_le(p);
    float val = 0.0f;
    std::memcpy(&val, &bits, sizeof(val));
    return val;
}

[[nodiscard]] inline bool valid_str_or_none(uint32_t idx, size_t str_count) noexcept {
    return idx == kInvalidIdx || static_cast<size_t>(idx) < str_count;
}

[[nodiscard]] inline bool check_mul_add(size_t& acc, size_t count, size_t stride) noexcept {
    if (stride != 0 && count > (static_cast<size_t>(-1) - acc) / stride) {
        return false;
    }
    acc += count * stride;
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

bool read_json_string_view(std::string_view s, size_t& pos, std::string_view& out_raw) noexcept {
    skip_ws(s, pos);
    if (pos >= s.size() || s[pos] != '"') {
        return false;
    }
    ++pos;
    const size_t start = pos;
    while (pos < s.size()) {
        const char c = s[pos];
        if (c == '\\') {
            pos += 2;
            continue;
        }
        if (c == '"') {
            out_raw = s.substr(start, pos - start);
            ++pos;
            return true;
        }
        ++pos;
    }
    return false;
}

bool skip_json_value(std::string_view s, size_t& pos) noexcept {
    skip_ws(s, pos);
    if (pos >= s.size()) {
        return false;
    }
    const char c = s[pos];
    if (c == '"') {
        std::string_view dummy;
        return read_json_string_view(s, pos, dummy);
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
    return true;
}

[[nodiscard]] bool is_color_token_key(std::string_view k) noexcept {
    return k == "bg" || k == "surface" || k == "surface_raised" || k == "border" ||
           k == "fg" || k == "fg_muted" || k == "accent" || k == "good" || k == "warn" ||
           k == "danger" || (k.size() >= 7 && k.substr(0, 7) == "cursor.");
}

} // namespace

std::optional<double> UiProp::as_f64() const noexcept {
    if (type == PropType::F64) {
        double v = 0.0;
        std::memcpy(&v, &raw, sizeof(v));
        return v;
    }
    if (type == PropType::I64) {
        return static_cast<double>(static_cast<int64_t>(raw));
    }
    return std::nullopt;
}

void UiNodeArena::reserve_for_steady_state(
    size_t node_cap,
    size_t prop_cap,
    size_t child_cap,
    size_t string_cap,
    size_t utf8_cap,
    size_t watch_cap,
    size_t cmd_cap,
    size_t action_cap) {
    nodes_.reserve(node_cap);
    props_.reserve(prop_cap);
    child_indices_.reserve(child_cap);
    spans_.reserve(string_cap);
    utf8_.reserve(utf8_cap);
    watches_.reserve(watch_cap);
    commands_.reserve(cmd_cap);
    actions_.reserve(action_cap);
    visit_state_.reserve(node_cap);
    dfs_stack_.reserve(node_cap);
}

void UiNodeArena::clear() noexcept {
    valid_ = false;
    surface_id_str_ = kInvalidIdx;
    title_str_ = kInvalidIdx;
    local_defaults_str_ = kInvalidIdx;
    tokens_json_str_ = kInvalidIdx;
    root_idx_ = kInvalidIdx;
    nodes_.clear();
    child_indices_.clear();
    props_.clear();
    watches_.clear();
    commands_.clear();
    actions_.clear();
    spans_.clear();
    utf8_.clear();
}

bool UiNodeArena::decode_from(const uint8_t* data, size_t len, std::string& out_error) {
    clear();
    out_error.clear();

    if (data == nullptr || len < kNxuiHeaderBytes) {
        out_error = "NXUI arena buffer truncated before 60-byte header";
        return false;
    }

    const uint32_t magic = read_u32_le(data + 0);
    if (magic != kNxuiMagic) {
        out_error = "NXUI invalid magic header";
        return false;
    }
    const uint32_t version = read_u32_le(data + 4);
    if (version != kNxuiVersion) {
        out_error = "NXUI unsupported arena version";
        return false;
    }

    const uint32_t surface_id_str = read_u32_le(data + 8);
    const uint32_t title_str = read_u32_le(data + 12);
    const uint32_t local_defaults_str = read_u32_le(data + 16);
    const uint32_t tokens_json_str = read_u32_le(data + 20);
    const uint32_t root_idx = read_u32_le(data + 24);
    const uint32_t node_count = read_u32_le(data + 28);
    const uint32_t prop_count = read_u32_le(data + 32);
    const uint32_t child_idx_count = read_u32_le(data + 36);
    const uint32_t watch_count = read_u32_le(data + 40);
    const uint32_t command_count = read_u32_le(data + 44);
    const uint32_t action_count = read_u32_le(data + 48);
    const uint32_t string_count = read_u32_le(data + 52);
    const uint32_t utf8_total_bytes = read_u32_le(data + 56);

    size_t expected_len = kNxuiHeaderBytes;
    if (!check_mul_add(expected_len, node_count, kNxuiNodeBytes) ||
        !check_mul_add(expected_len, child_idx_count, sizeof(uint32_t)) ||
        !check_mul_add(expected_len, prop_count, kNxuiPropBytes) ||
        !check_mul_add(expected_len, watch_count, sizeof(uint32_t)) ||
        !check_mul_add(expected_len, command_count, kNxuiCommandBytes) ||
        !check_mul_add(expected_len, action_count, kNxuiActionBytes) ||
        !check_mul_add(expected_len, string_count, kNxuiSpanBytes) ||
        !check_mul_add(expected_len, utf8_total_bytes, 1u)) {
        out_error = "NXUI section sizes overflow size_t";
        return false;
    }

    if (len != expected_len) {
        out_error = "NXUI payload size mismatch";
        return false;
    }

    if (node_count == 0 || root_idx >= node_count) {
        out_error = "NXUI invalid root node index";
        return false;
    }

    if (surface_id_str == kInvalidIdx ||
        !valid_str_or_none(surface_id_str, string_count) ||
        !valid_str_or_none(title_str, string_count) ||
        !valid_str_or_none(local_defaults_str, string_count) ||
        !valid_str_or_none(tokens_json_str, string_count)) {
        out_error = "NXUI header contains out-of-range string index";
        return false;
    }

    size_t pos = kNxuiHeaderBytes;

    nodes_.resize(node_count);
    for (uint32_t i = 0; i < node_count; ++i) {
        const uint8_t* p = data + pos;
        pos += kNxuiNodeBytes;

        const uint8_t raw_kind = p[0];
        const uint8_t raw_tone = p[1];
        if (raw_kind >= kWidgetKindCount || raw_tone >= kToneCount) {
            clear();
            out_error = "NXUI node kind or tone out of range";
            return false;
        }
        UiNode n{};
        n.kind = static_cast<WidgetKind>(raw_kind);
        n.tone = static_cast<Tone>(raw_tone);
        n.flags = read_u16_le(p + 2);
        n.id = read_u32_le(p + 4);
        n.key_str = read_u32_le(p + 8);
        n.label_str = read_u32_le(p + 12);
        n.value_str = read_u32_le(p + 16);
        n.action_idx = read_u32_le(p + 20);
        n.parent_idx = read_u32_le(p + 24);
        n.child_start = read_u32_le(p + 28);
        n.child_count = read_u32_le(p + 32);
        n.prop_start = read_u32_le(p + 36);
        n.prop_count = read_u32_le(p + 40);
        n.metric_a = read_f32_le(p + 44);
        n.metric_b = read_f32_le(p + 48);

        if (!valid_str_or_none(n.key_str, string_count) ||
            !valid_str_or_none(n.label_str, string_count) ||
            !valid_str_or_none(n.value_str, string_count) ||
            (n.action_idx != kInvalidIdx && n.action_idx >= action_count) ||
            (n.parent_idx != kInvalidIdx && n.parent_idx >= node_count) ||
            static_cast<uint64_t>(n.child_start) + n.child_count > child_idx_count ||
            static_cast<uint64_t>(n.prop_start) + n.prop_count > prop_count ||
            !std::isfinite(n.metric_a) ||
            !std::isfinite(n.metric_b)) {
            clear();
            out_error = "NXUI node references out-of-range span or index";
            return false;
        }
        nodes_[i] = n;
    }

    child_indices_.resize(child_idx_count);
    for (uint32_t i = 0; i < child_idx_count; ++i) {
        const uint32_t cidx = read_u32_le(data + pos);
        pos += sizeof(uint32_t);
        if (cidx >= node_count) {
            clear();
            out_error = "NXUI child index out of range";
            return false;
        }
        child_indices_[i] = cidx;
    }

    props_.resize(prop_count);
    for (uint32_t i = 0; i < prop_count; ++i) {
        const uint8_t* p = data + pos;
        pos += kNxuiPropBytes;
        const uint32_t k_str = read_u32_le(p + 0);
        const uint8_t ptype = p[4];
        const uint64_t raw = read_u64_le(p + 8);
        if (k_str >= string_count || ptype > static_cast<uint8_t>(PropType::Json)) {
            clear();
            out_error = "NXUI property out of range";
            return false;
        }
        const PropType pt = static_cast<PropType>(ptype);
        if ((pt == PropType::Str || pt == PropType::Json) && raw >= string_count) {
            clear();
            out_error = "NXUI string property index out of range";
            return false;
        }
        props_[i] = UiProp{k_str, pt, raw};
    }

    watches_.resize(watch_count);
    for (uint32_t i = 0; i < watch_count; ++i) {
        const uint32_t w = read_u32_le(data + pos);
        pos += sizeof(uint32_t);
        if (w >= string_count) {
            clear();
            out_error = "NXUI watch string index out of range";
            return false;
        }
        watches_[i] = w;
    }

    commands_.resize(command_count);
    for (uint32_t i = 0; i < command_count; ++i) {
        const uint8_t* p = data + pos;
        pos += kNxuiCommandBytes;
        UiCommand cmd{};
        cmd.id_str = read_u32_le(p + 0);
        cmd.title_str = read_u32_le(p + 4);
        cmd.handler_str = read_u32_le(p + 8);
        cmd.shortcut_str = read_u32_le(p + 12);
        cmd.capability_str = read_u32_le(p + 16);
        cmd.confirm_str = read_u32_le(p + 20);
        cmd.trace_action_str = read_u32_le(p + 24);
        cmd.palette = p[28] != 0;

        if (cmd.id_str == kInvalidIdx ||
            !valid_str_or_none(cmd.id_str, string_count) ||
            !valid_str_or_none(cmd.title_str, string_count) ||
            !valid_str_or_none(cmd.handler_str, string_count) ||
            !valid_str_or_none(cmd.shortcut_str, string_count) ||
            !valid_str_or_none(cmd.capability_str, string_count) ||
            !valid_str_or_none(cmd.confirm_str, string_count) ||
            !valid_str_or_none(cmd.trace_action_str, string_count)) {
            clear();
            out_error = "NXUI command string index out of range";
            return false;
        }
        commands_[i] = cmd;
    }

    actions_.resize(action_count);
    for (uint32_t i = 0; i < action_count; ++i) {
        const uint8_t* p = data + pos;
        pos += kNxuiActionBytes;
        const uint8_t akind = p[0];
        if (akind > static_cast<uint8_t>(IntentKind::SetLocal)) {
            clear();
            out_error = "NXUI action kind out of range";
            return false;
        }
        UiAction act{};
        act.kind = static_cast<IntentKind>(akind);
        act.has_confirm = p[1] != 0;
        act.target_str = read_u32_le(p + 4);
        act.payload_str = read_u32_le(p + 8);
        act.confirm_title_str = read_u32_le(p + 12);
        act.confirm_body_str = read_u32_le(p + 16);

        if (act.target_str == kInvalidIdx ||
            !valid_str_or_none(act.target_str, string_count) ||
            !valid_str_or_none(act.payload_str, string_count) ||
            !valid_str_or_none(act.confirm_title_str, string_count) ||
            !valid_str_or_none(act.confirm_body_str, string_count)) {
            clear();
            out_error = "NXUI action string index out of range";
            return false;
        }
        actions_[i] = act;
    }

    spans_.resize(string_count);
    for (uint32_t i = 0; i < string_count; ++i) {
        const uint8_t* p = data + pos;
        pos += kNxuiSpanBytes;
        const uint32_t off = read_u32_le(p + 0);
        const uint32_t slen = read_u32_le(p + 4);
        if (static_cast<uint64_t>(off) + slen > utf8_total_bytes) {
            clear();
            out_error = "NXUI string span exceeds utf8 pool";
            return false;
        }
        spans_[i] = UiStringSpan{off, slen};
    }

    utf8_.resize(utf8_total_bytes);
    if (utf8_total_bytes > 0) {
        std::memcpy(utf8_.data(), data + pos, utf8_total_bytes);
    }

    // Verify tree acyclicity iteratively using pre-reserved buffers (0 steady-state allocs).
    visit_state_.assign(node_count, 0);
    dfs_stack_.clear();
    dfs_stack_.push_back(root_idx);
    visit_state_[root_idx] = 1;
    while (!dfs_stack_.empty()) {
        const uint32_t cur = dfs_stack_.back();
        dfs_stack_.pop_back();
        const UiNode& node = nodes_[cur];
        for (uint32_t i = 0; i < node.child_count; ++i) {
            const uint32_t ch = child_indices_[node.child_start + i];
            if (visit_state_[ch] != 0) {
                clear();
                out_error = "NXUI node tree contains a cycle or shared child DAG edge";
                return false;
            }
            visit_state_[ch] = 1;
            dfs_stack_.push_back(ch);
        }
    }

    surface_id_str_ = surface_id_str;
    title_str_ = title_str;
    local_defaults_str_ = local_defaults_str;
    tokens_json_str_ = tokens_json_str;
    root_idx_ = root_idx;
    valid_ = true;

    if (str(surface_id_str_).empty()) {
        clear();
        out_error = "NXUI surface id must not be empty";
        return false;
    }
    return true;
}

bool UiNodeArena::validate_policy(
    const LockedUiPolicy& policy,
    std::string& out_violation) const {
    out_violation.clear();
    if (!valid_) {
        out_violation = "cannot validate invalid arena";
        return false;
    }

    for (uint32_t w_idx : watches_) {
        const std::string_view w = str(w_idx);
        if (w.empty() || policy.is_watch_forbidden(w)) {
            out_violation = "locked_policy_violation: forbidden watch prefix '";
            out_violation.append(w);
            out_violation.push_back('\'');
            return false;
        }
    }

    for (const UiCommand& cmd : commands_) {
        const std::string_view id = str(cmd.id_str);
        if (policy.is_command_reserved(id)) {
            out_violation = "locked_policy_violation: reserved command prefix '";
            out_violation.append(id);
            out_violation.push_back('\'');
            return false;
        }
        const std::string_view sc = str(cmd.shortcut_str);
        if (policy.is_chord_locked(sc)) {
            out_violation = "locked_policy_violation: locked rescue/client chord '";
            out_violation.append(sc);
            out_violation.push_back('\'');
            return false;
        }
    }

    const std::string_view tj = tokens_json();
    if (!tj.empty()) {
        size_t pos = 0;
        skip_ws(tj, pos);
        if (pos >= tj.size() || tj[pos] != '{') {
            out_violation = "locked_policy_violation: tokens JSON must be an object";
            return false;
        }
        ++pos;
        skip_ws(tj, pos);
        while (pos < tj.size() && tj[pos] != '}') {
            std::string_view key;
            if (!read_json_string_view(tj, pos, key)) {
                out_violation = "locked_policy_violation: malformed tokens JSON key";
                return false;
            }
            if (policy.is_token_locked(key)) {
                out_violation = "locked_policy_violation: cannot override locked token '";
                out_violation.append(key);
                out_violation.push_back('\'');
                return false;
            }
            skip_ws(tj, pos);
            if (pos >= tj.size() || tj[pos] != ':') {
                out_violation = "locked_policy_violation: malformed tokens JSON colon";
                return false;
            }
            ++pos;
            skip_ws(tj, pos);
            if (pos < tj.size() && tj[pos] == '"') {
                std::string_view sval;
                if (!read_json_string_view(tj, pos, sval)) {
                    out_violation = "locked_policy_violation: malformed token string value";
                    return false;
                }
                if (is_color_token_key(key) && !is_valid_hex_color(sval)) {
                    out_violation = "locked_policy_violation: invalid hex color for token '";
                    out_violation.append(key);
                    out_violation.push_back('\'');
                    return false;
                }
            } else {
                if (!skip_json_value(tj, pos)) {
                    out_violation = "locked_policy_violation: malformed token value";
                    return false;
                }
            }
            skip_ws(tj, pos);
            if (pos < tj.size() && tj[pos] == ',') {
                ++pos;
                skip_ws(tj, pos);
            } else {
                break;
            }
        }
    }

    return true;
}

std::string_view UiNodeArena::str(uint32_t idx) const noexcept {
    if (idx == kInvalidIdx || idx >= spans_.size()) {
        return std::string_view{};
    }
    const UiStringSpan& s = spans_[idx];
    return std::string_view(utf8_.data() + s.offset, s.len);
}

std::string_view UiNodeArena::prop_str(const UiProp& p) const noexcept {
    if (p.type != PropType::Str && p.type != PropType::Json) {
        return std::string_view{};
    }
    if (p.raw >= spans_.size()) {
        return std::string_view{};
    }
    return str(static_cast<uint32_t>(p.raw));
}

std::optional<uint32_t> UiNodeArena::find_node_by_key(std::string_view key) const noexcept {
    if (key.empty()) {
        return std::nullopt;
    }
    for (size_t i = 0; i < nodes_.size(); ++i) {
        if (str(nodes_[i].key_str) == key) {
            return static_cast<uint32_t>(i);
        }
    }
    return std::nullopt;
}

const UiProp* UiNodeArena::find_prop(uint32_t node_idx, std::string_view prop_key) const noexcept {
    if (node_idx >= nodes_.size()) {
        return nullptr;
    }
    const UiNode& n = nodes_[node_idx];
    for (uint32_t i = 0; i < n.prop_count; ++i) {
        const UiProp& p = props_[n.prop_start + i];
        if (str(p.key_str) == prop_key) {
            return &p;
        }
    }
    return nullptr;
}

const UiCommand* UiNodeArena::find_command(std::string_view cmd_id) const noexcept {
    for (const UiCommand& c : commands_) {
        if (str(c.id_str) == cmd_id) {
            return &c;
        }
    }
    return nullptr;
}

const UiCommand* UiNodeArena::find_command_by_shortcut(std::string_view shortcut) const noexcept {
    if (shortcut.empty()) {
        return nullptr;
    }
    for (const UiCommand& c : commands_) {
        if (str(c.shortcut_str) == shortcut) {
            return &c;
        }
    }
    return nullptr;
}

bool UiNodeArena::watches_match(std::string_view mutated_key) const noexcept {
    for (uint32_t w_idx : watches_) {
        const std::string_view w = str(w_idx);
        if (!w.empty() && mutated_key.size() >= w.size() &&
            mutated_key.substr(0, w.size()) == w) {
            return true;
        }
    }
    return false;
}

ArenaCapacitySnapshot UiNodeArena::capacity_snapshot() const noexcept {
    return ArenaCapacitySnapshot{
        nodes_.capacity(),
        child_indices_.capacity(),
        props_.capacity(),
        watches_.capacity(),
        commands_.capacity(),
        actions_.capacity(),
        spans_.capacity(),
        utf8_.capacity(),
        visit_state_.capacity(),
    };
}


void UiNodeArena::build_error_fallback(
    std::string_view surface_id,
    std::string_view title,
    std::string_view message) {
    clear();
    auto intern = [&](std::string_view s) -> uint32_t {
        const uint32_t off = static_cast<uint32_t>(utf8_.size());
        const uint32_t len = static_cast<uint32_t>(s.size());
        utf8_.insert(utf8_.end(), s.begin(), s.end());
        const uint32_t idx = static_cast<uint32_t>(spans_.size());
        spans_.push_back(UiStringSpan{off, len});
        return idx;
    };

    surface_id_str_ = intern(surface_id);
    title_str_ = intern(title);
    const uint32_t root_key = intern("__nexus_error_panel");
    const uint32_t text_key = intern("__nexus_error_text");
    const uint32_t msg_str = intern(message);

    UiNode root{};
    root.kind = WidgetKind::Card;
    root.tone = Tone::Danger;
    root.id = 1u;
    root.key_str = root_key;
    root.label_str = title_str_;
    root.parent_idx = kInvalidIdx;
    root.child_start = 0u;
    root.child_count = 1u;

    UiNode text{};
    text.kind = WidgetKind::Text;
    text.tone = Tone::Danger;
    text.id = 2u;
    text.key_str = text_key;
    text.label_str = msg_str;
    text.value_str = msg_str;
    text.parent_idx = 0u;

    nodes_.push_back(root);
    nodes_.push_back(text);
    child_indices_.push_back(1u);
    root_idx_ = 0u;
    valid_ = true;
}

} // namespace nexus::ui_kit
