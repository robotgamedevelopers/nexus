#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nexus::ui_kit {

inline constexpr uint32_t kInvalidIdx = 0xFFFFFFFFu;

enum class WidgetKind : uint8_t {
    // Layout & Chrome (0..11)
    Column = 0,
    Row = 1,
    Stack = 2,
    Split = 3,
    Grid = 4,
    Scroll = 5,
    Card = 6,
    Section = 7,
    Collapsible = 8,
    Tabs = 9,
    Modal = 10,
    Toolbar = 11,
    // Content & Data (12..18)
    Text = 12,
    Badge = 13,
    Markdown = 14,
    CodeDiff = 15,
    KvList = 16,
    DataTable = 17,
    EmptyState = 18,
    // Telemetry & Embedded Slots (19..25)
    CursorPip = 19,
    KnightRider = 20,
    Meter = 21,
    Sparkline = 22,
    LogStream = 23,
    TerminalSlot = 24,
    Composer = 25,
    // Interactive Controls (26..31)
    Button = 26,
    Toggle = 27,
    Segmented = 28,
    Select = 29,
    TextInput = 30,
    SearchInput = 31,
};

inline constexpr uint8_t kWidgetKindCount = 32;

enum class Tone : uint8_t {
    Default = 0,
    Neutral = 1,
    Accent = 2,
    Good = 3,
    Warn = 4,
    Danger = 5,
};

inline constexpr uint8_t kToneCount = 6;

enum class IntentKind : uint8_t {
    Command = 0,
    SetLocal = 1,
};

enum class PropType : uint8_t {
    Null = 0,
    Bool = 1,
    I64 = 2,
    F64 = 3,
    Str = 4,
    Json = 5,
};

enum NodeFlag : uint16_t {
    kNodeFlagNone = 0,
    kNodeFlagHasKey = 1u << 0,
    kNodeFlagDisabled = 1u << 1,
    kNodeFlagOpenOrChecked = 1u << 2,
    kNodeFlagVirtualized = 1u << 3,
    kNodeFlagMonospace = 1u << 4,
    kNodeFlagSelectable = 1u << 5,
    kNodeFlagFollowTail = 1u << 6,
    kNodeFlagMultiline = 1u << 7,
};

// Exact R239 cursor glyph look semantics.
enum class CursorPipLook : uint8_t {
    Pulse = 0,   // Running OR stopped while waiting on queued prompt / pending operation / wake
    Grey = 1,    // Stopped AND idle (not waiting on anything)
    Red = 2,     // Broken
    Outline = 3, // Lost
    None = 4,    // Out of credits
};

struct CursorPipInputs {
    bool running = false;
    bool waiting_on_pending = false;
    bool broken = false;
    bool lost = false;
    bool out_of_credits = false;
};

[[nodiscard]] inline constexpr CursorPipLook compute_cursor_pip_look(const CursorPipInputs& in) noexcept {
    if (in.broken) {
        return CursorPipLook::Red;
    }
    if (in.lost) {
        return CursorPipLook::Outline;
    }
    if (in.out_of_credits) {
        return CursorPipLook::None;
    }
    if (in.running || in.waiting_on_pending) {
        return CursorPipLook::Pulse;
    }
    return CursorPipLook::Grey;
}

[[nodiscard]] inline constexpr std::string_view cursor_pip_look_name(CursorPipLook look) noexcept {
    std::string_view name = "grey";
    switch (look) {
        case CursorPipLook::Pulse: name = "pulse"; break;
        case CursorPipLook::Grey: name = "grey"; break;
        case CursorPipLook::Red: name = "red"; break;
        case CursorPipLook::Outline: name = "outline"; break;
        case CursorPipLook::None: name = "none"; break;
    }
    return name;
}

[[nodiscard]] inline constexpr std::string_view widget_kind_name(WidgetKind kind) noexcept {
    std::string_view name = "unknown";
    switch (kind) {
        case WidgetKind::Column: name = "column"; break;
        case WidgetKind::Row: name = "row"; break;
        case WidgetKind::Stack: name = "stack"; break;
        case WidgetKind::Split: name = "split"; break;
        case WidgetKind::Grid: name = "grid"; break;
        case WidgetKind::Scroll: name = "scroll"; break;
        case WidgetKind::Card: name = "card"; break;
        case WidgetKind::Section: name = "section"; break;
        case WidgetKind::Collapsible: name = "collapsible"; break;
        case WidgetKind::Tabs: name = "tabs"; break;
        case WidgetKind::Modal: name = "modal"; break;
        case WidgetKind::Toolbar: name = "toolbar"; break;
        case WidgetKind::Text: name = "text"; break;
        case WidgetKind::Badge: name = "badge"; break;
        case WidgetKind::Markdown: name = "markdown"; break;
        case WidgetKind::CodeDiff: name = "code_diff"; break;
        case WidgetKind::KvList: name = "kv_list"; break;
        case WidgetKind::DataTable: name = "data_table"; break;
        case WidgetKind::EmptyState: name = "empty_state"; break;
        case WidgetKind::CursorPip: name = "cursor_pip"; break;
        case WidgetKind::KnightRider: name = "knight_rider"; break;
        case WidgetKind::Meter: name = "meter"; break;
        case WidgetKind::Sparkline: name = "sparkline"; break;
        case WidgetKind::LogStream: name = "log_stream"; break;
        case WidgetKind::TerminalSlot: name = "terminal_slot"; break;
        case WidgetKind::Composer: name = "composer"; break;
        case WidgetKind::Button: name = "button"; break;
        case WidgetKind::Toggle: name = "toggle"; break;
        case WidgetKind::Segmented: name = "segmented"; break;
        case WidgetKind::Select: name = "select"; break;
        case WidgetKind::TextInput: name = "text_input"; break;
        case WidgetKind::SearchInput: name = "search_input"; break;
    }
    return name;
}

[[nodiscard]] inline constexpr std::string_view tone_name(Tone t) noexcept {
    std::string_view name = "default";
    switch (t) {
        case Tone::Default: name = "default"; break;
        case Tone::Neutral: name = "neutral"; break;
        case Tone::Accent: name = "accent"; break;
        case Tone::Good: name = "good"; break;
        case Tone::Warn: name = "warn"; break;
        case Tone::Danger: name = "danger"; break;
    }
    return name;
}

struct ThemeTokens {
    std::string bg = "#0b0f17";
    std::string surface = "#121826";
    std::string surface_raised = "#182032";
    std::string border = "#273248";
    std::string fg = "#e5ecf6";
    std::string fg_muted = "#9aa7bd";
    std::string accent = "#58a6ff";
    std::string good = "#3fb950";
    std::string warn = "#d29922";
    std::string danger = "#f85149";
    std::string cursor_running_blue = "#3b82f6";
    std::string cursor_grey = "#6b7280";
    std::string cursor_down_red = "#ef4444";
    std::string cursor_outline = "#93c5fd";
    float tab_height = 52.0f;
    float tab_item_height = 42.0f;
};

struct LockedUiPolicy {
    std::vector<std::string_view> locked_chords{
        "Ctrl+Shift+Esc",
        "Cmd+Option+Shift+Escape",
        "Cmd+Ctrl+Q",
        "Super+L",
    };
    std::vector<std::string_view> forbidden_watch_prefixes{
        "__internal/",
        "system/",
        "secrets/",
        "vault/raw/",
    };
    std::vector<std::string_view> reserved_command_prefixes{
        "core.",
        "rescue.",
        "system.",
    };
    std::vector<std::string_view> locked_token_keys{
        "cursor.down_red",
        "rescue.bg",
        "rescue.fg",
        "overlay.min_contrast",
    };

    [[nodiscard]] bool is_chord_locked(std::string_view shortcut) const noexcept {
        if (shortcut.empty()) {
            return false;
        }
        for (std::string_view locked : locked_chords) {
            if (shortcut == locked) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool is_watch_forbidden(std::string_view prefix) const noexcept {
        for (std::string_view bad : forbidden_watch_prefixes) {
            if (prefix.size() >= bad.size() && prefix.substr(0, bad.size()) == bad) {
                return true;
            }
            if (bad.size() > prefix.size() && bad.substr(0, prefix.size()) == prefix) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool is_command_reserved(std::string_view cmd_id) const noexcept {
        for (std::string_view pfx : reserved_command_prefixes) {
            if (cmd_id.size() >= pfx.size() && cmd_id.substr(0, pfx.size()) == pfx) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool is_token_locked(std::string_view token_key) const noexcept {
        for (std::string_view locked : locked_token_keys) {
            if (token_key == locked) {
                return true;
            }
        }
        return false;
    }
};

[[nodiscard]] inline bool is_valid_hex_color(std::string_view v) noexcept {
    if (v.size() != 7 && v.size() != 9) {
        return false;
    }
    if (v[0] != '#') {
        return false;
    }
    for (size_t i = 1; i < v.size(); ++i) {
        const char c = v[i];
        const bool is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!is_hex) {
            return false;
        }
    }
    return true;
}

} // namespace nexus::ui_kit
