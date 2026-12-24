#include "../window/composer_key_event.h"
#include "../window/prompt_clipboard.h"
#include "application_module.h"
#include "app/window/prompt_clipboard.h"
#include "frame_rasterizer.h"
#include "handover_envelope.h"
#include "overlay_controller.h"
#include "surface_bridge.h"

#include "app/runtime/runtime.h"
#include "interface/interface.h"
#include "platform/platform.h"
#include "starlark.h"
#include "ui_reconciler.h"
#include "window_shell.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <chrono>
#include <thread>
#include <utility>
#include <vector>

namespace nexus::app::application {
namespace {

struct EffectiveConfig {
    std::string version;
    std::string build_tag;
    std::uint32_t accent_rgba = 0x58A6FFFFu;
    std::string fault_mode = "none";
    std::uint32_t crash_after_ticks = 0;
    std::string app_dir;
    std::string repo_root;
};

struct BorrowedHandle {
    explicit BorrowedHandle(core::platform::native_handle raw) : handle(raw) {}
    BorrowedHandle(const BorrowedHandle&) = delete;
    BorrowedHandle& operator=(const BorrowedHandle&) = delete;
    ~BorrowedHandle() { (void)handle.release(); }
    core::platform::Handle handle;
};

std::string env_or_empty(const char* name) {
    std::string v;
    if (core::platform::environment_value(name, v)) return v;
    return {};
}

EffectiveConfig resolve_config(const BridgeBuildVariant& variant, const char* arg_app_dir = nullptr, const char* arg_repo_root = nullptr) {
    EffectiveConfig cfg{};
    cfg.version = variant.version ? variant.version : "2.0.0";
    cfg.build_tag = variant.build_tag ? variant.build_tag : "v2.0.0-bridge";
    cfg.accent_rgba = variant.accent_rgba;
    cfg.fault_mode = variant.crash_probation ? "crash_probation" : "none";
    cfg.app_dir = (arg_app_dir && *arg_app_dir) ? std::string(arg_app_dir) : env_or_empty("NEXUS_APP_DIR");
    cfg.repo_root = (arg_repo_root && *arg_repo_root) ? std::string(arg_repo_root) : env_or_empty("NEXUS_APPLICATION_REPO_ROOT");
    if (cfg.repo_root.empty()) cfg.repo_root = env_or_empty("NEXUS_REPO_ROOT");

    if (!cfg.app_dir.empty()) {
        std::string txt;
        if (core::platform::read_file(cfg.app_dir + "/build_config.txt", 65536, txt).ok()) {
            AppBuildConfig parsed{};
            if (AppBuildConfig::decode(txt, parsed)) {
                if (!parsed.build_tag.empty()) cfg.build_tag = parsed.build_tag;
                if (parsed.accent_rgba != 0) cfg.accent_rgba = parsed.accent_rgba;
                if (!parsed.fault_mode.empty()) cfg.fault_mode = parsed.fault_mode;
                cfg.crash_after_ticks = parsed.crash_after_ticks;
            }
        }
    }
    const std::string env_fault = env_or_empty("NEXUS_APPLICATION_FAULT");
    if (!env_fault.empty()) cfg.fault_mode = env_fault;
    return cfg;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char ch : s) {
        if (ch == '"' || ch == '\\') {
            out.push_back('\\');
            out.push_back(ch);
        } else if (ch == '\n') {
            out.append("\\n");
        } else if (ch == '\r') {
            out.append("\\r");
        } else if (ch == '\t') {
            out.append("\\t");
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool read_text_file(const std::filesystem::path& p, std::string& out) {
    std::ifstream in(p, std::ios::in | std::ios::binary);
    if (!in.is_open()) return false;
    out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return true;
}

constexpr const char* kEmbeddedTestingStar = R"(
def assert_eq(a, b, msg = ""):
    if a != b:
        fail(msg if msg else "assert_eq failed")

def assert_true(v, msg = ""):
    if not v:
        fail(msg if msg else "assert_true failed")

def assert_false(v, msg = ""):
    if v:
        fail(msg if msg else "assert_false failed")

def assert_fails(fn, msg = ""):
    fail("assert_fails unavailable in embedded fallback")
)";

constexpr const char* kEmbeddedUiStar = R"(
def _mk(kind, key = None, tone = "default", label = None, value = None, props = {}, children = []):
    return {
        "kind": kind,
        "key": key,
        "tone": tone,
        "label": label,
        "value": value,
        "props": dict(props),
        "children": list(children),
    }

def _surface(id, title, root, watches = [], commands = [], local_defaults = {}, tokens = {}):
    return {
        "kind": "surface",
        "id": id,
        "title": title,
        "watches": watches,
        "commands": commands,
        "local_defaults": local_defaults,
        "tokens": tokens,
        "root": root,
    }

def _column(children = [], key = None, tone = "default", props = {}): return _mk("column", key = key, tone = tone, props = props, children = children)
def _row(children = [], key = None, tone = "default", props = {}): return _mk("row", key = key, tone = tone, props = props, children = children)
def _card(title = None, children = [], key = None, tone = "default", props = {}): return _mk("card", key = key, tone = tone, label = title, props = props, children = children)
def _text(value = "", key = None, tone = "default", props = {}): return _mk("text", key = key, tone = tone, value = value, props = props)
def _badge(label = "", key = None, tone = "good", props = {}): return _mk("badge", key = key, tone = tone, label = label, props = props)
def _meter(value = 0, max_value = 100, label = "", key = None, tone = "accent"): return _mk("meter", key = key, tone = tone, label = label, props = {"value": value, "max_value": max_value})
def _kr(active = 0, lamps = 5, key = None): return _mk("knight_rider", key = key, props = {"active": active, "lamps": lamps})

def _transcript_slot(key = None):
    return _mk("scroll", key = key, props = {"session_transcript": True})

ui = struct(
    transcript_slot = _transcript_slot,
    surface = _surface,
    column = _column,
    row = _row,
    card = _card,
    text = _text,
    badge = _badge,
    meter = _meter,
    knight_rider = _kr,
    viewport_class = lambda ctx: "desktop",
)
)";

constexpr const char* kBridgePanelStar = R"(
load("ui.star", "ui")

def view(ctx):
    build_tag = ctx.get("build_tag", "v2.0.0")
    selected = ctx.get("selected_card", "none")
    flt = ctx.get("filter", "")
    overlay_vis = "visible" if ctx.get("overlay_visible", True) else "hidden"
    return ui.surface(
        id = "bridge.workspace",
        title = "Nexus v2 Workspace",
        watches = ["sprint/"],
        local_defaults = {"ws.filter": ""},
        tokens = {"accent": "#58a6ff"},
        root = ui.column([
            ui.row([
                ui.badge("NEXUS " + build_tag, tone = "good", key = "ws.badge"),
                ui.badge("OVERLAY " + overlay_vis, tone = "accent", key = "ws.overlay"),
                ui.knight_rider(active = int(ctx.get("frame_seq", 1)) % 5, lamps = 5, key = "ws.kr"),
            ], key = "ws.hdr"),
            ui.card(title = "S9 Sprint & A11 Bridge", key = "ws.card", children = [
                ui.text("filter=" + flt + " card=" + selected, key = "ws.meta"),
                ui.meter(value = 82, max_value = 100, label = "Fleet", key = "ws.meter"),
            ]),
        ] + ([ui.transcript_slot(key = "ws.transcript")] if ctx.get("ai_transcript", False) else []), key = "ws.root"),
    )
)";

window::WidgetKind to_window_widget_kind(ui_kit::WidgetKind k) noexcept {
    switch (k) {
    case ui_kit::WidgetKind::Column: return window::WidgetKind::Column;
    case ui_kit::WidgetKind::Row: return window::WidgetKind::Row;
    case ui_kit::WidgetKind::Stack: return window::WidgetKind::Stack;
    case ui_kit::WidgetKind::Split: return window::WidgetKind::Split;
    case ui_kit::WidgetKind::Grid: return window::WidgetKind::Grid;
    case ui_kit::WidgetKind::Scroll: return window::WidgetKind::Scroll;
    case ui_kit::WidgetKind::Card: return window::WidgetKind::Card;
    case ui_kit::WidgetKind::Section: return window::WidgetKind::Section;
    case ui_kit::WidgetKind::Collapsible: return window::WidgetKind::Collapsible;
    case ui_kit::WidgetKind::Tabs: return window::WidgetKind::Tabs;
    case ui_kit::WidgetKind::Modal: return window::WidgetKind::Modal;
    case ui_kit::WidgetKind::Toolbar: return window::WidgetKind::Toolbar;
    case ui_kit::WidgetKind::Text: return window::WidgetKind::Text;
    case ui_kit::WidgetKind::Badge: return window::WidgetKind::Badge;
    case ui_kit::WidgetKind::Markdown: return window::WidgetKind::Markdown;
    case ui_kit::WidgetKind::CodeDiff: return window::WidgetKind::CodeDiff;
    case ui_kit::WidgetKind::KvList: return window::WidgetKind::KvList;
    case ui_kit::WidgetKind::DataTable: return window::WidgetKind::DataTable;
    case ui_kit::WidgetKind::EmptyState: return window::WidgetKind::EmptyState;
    case ui_kit::WidgetKind::CursorPip: return window::WidgetKind::CursorPip;
    case ui_kit::WidgetKind::KnightRider: return window::WidgetKind::KnightRider;
    case ui_kit::WidgetKind::Meter: return window::WidgetKind::Meter;
    case ui_kit::WidgetKind::Sparkline: return window::WidgetKind::Sparkline;
    case ui_kit::WidgetKind::LogStream: return window::WidgetKind::LogStream;
    case ui_kit::WidgetKind::TerminalSlot: return window::WidgetKind::TerminalSlot;
    case ui_kit::WidgetKind::Composer: return window::WidgetKind::Composer;
    case ui_kit::WidgetKind::Button: return window::WidgetKind::Button;
    case ui_kit::WidgetKind::Toggle: return window::WidgetKind::Toggle;
    case ui_kit::WidgetKind::Segmented: return window::WidgetKind::Segmented;
    case ui_kit::WidgetKind::Select: return window::WidgetKind::Select;
    case ui_kit::WidgetKind::TextInput: return window::WidgetKind::TextInput;
    case ui_kit::WidgetKind::SearchInput: return window::WidgetKind::SearchInput;
    }
    return window::WidgetKind::Column;
}

void apply_tone_style(ui_kit::Tone t, std::uint32_t accent_rgba, window::WidgetStyle& st) noexcept {
    switch (t) {
    case ui_kit::Tone::Default:
        st.fill_rgba = 0x161D2BFFu;
        st.border_rgba = 0x273248FFu;
        st.accent_rgba = accent_rgba;
        st.text_rgba = 0xE5ECF6FFu;
        break;
    case ui_kit::Tone::Neutral:
        st.fill_rgba = 0x1E2534FFu;
        st.border_rgba = 0x33415CFFu;
        st.accent_rgba = 0x9AA7BDFFu;
        st.text_rgba = 0xE5ECF6FFu;
        break;
    case ui_kit::Tone::Accent:
        st.fill_rgba = 0x172A46FFu;
        st.border_rgba = accent_rgba;
        st.accent_rgba = accent_rgba;
        st.text_rgba = 0xFFFFFFFFu;
        break;
    case ui_kit::Tone::Good:
        st.fill_rgba = 0x132E24FFu;
        st.border_rgba = 0x3FB950FFu;
        st.accent_rgba = 0x3FB950FFu;
        st.text_rgba = 0xE5ECF6FFu;
        break;
    case ui_kit::Tone::Warn:
        st.fill_rgba = 0x332711FFu;
        st.border_rgba = 0xD29922FFu;
        st.accent_rgba = 0xD29922FFu;
        st.text_rgba = 0xFFFFFFFFu;
        break;
    case ui_kit::Tone::Danger:
        st.fill_rgba = 0x3A1718FFu;
        st.border_rgba = 0xF85149FFu;
        st.accent_rgba = 0xF85149FFu;
        st.text_rgba = 0xFFFFFFFFu;
        break;
    }
}

window::WidgetTree build_widget_tree_from_ui(
    const ui_kit::UiPanelRuntime& panel,
    std::uint32_t accent_rgba,
    const std::string& extra_status) {
    window::WidgetTree tree;
    const auto& rnodes = panel.reconciler().nodes();
    const auto& arena = panel.last_good();
    const std::size_t count = arena.nodes().size();
    if (!panel.has_last_good() || rnodes.empty() || count == 0) {
        window::WidgetNode root{};
        root.kind = window::WidgetKind::Column;
        apply_tone_style(ui_kit::Tone::Default, accent_rgba, root.style);
        const std::uint32_t ridx = tree.add_node(std::move(root));
        window::WidgetNode txt{};
        txt.kind = window::WidgetKind::Badge;
        apply_tone_style(ui_kit::Tone::Accent, accent_rgba, txt.style);
        txt.label = extra_status;
        (void)tree.add_node(std::move(txt), ridx);
        return tree;
    }

    std::vector<std::uint32_t> mapped(count, window::kInvalidNode);
    for (std::size_t i = 0; i < count; ++i) {
        const ui_kit::UiNode& src = arena.nodes()[i];
        window::WidgetNode dst{};
        dst.kind = to_window_widget_kind(src.kind);
        if (dst.kind == window::WidgetKind::Scroll) {
            if (const auto* slot = arena.find_prop(static_cast<std::uint32_t>(i), "session_transcript")) {
                dst.session_transcript = slot->as_bool().value_or(false);
                if (dst.session_transcript) dst.style.flex_grow = 1.0f;
            }
        }
        apply_tone_style(src.tone, accent_rgba, dst.style);
        dst.label = std::string(arena.str(src.label_str));
        dst.text = std::string(arena.str(src.value_str));
        dst.enabled = !src.has_flag(ui_kit::kNodeFlagDisabled);
        dst.checked = src.has_flag(ui_kit::kNodeFlagOpenOrChecked);
        if (i < rnodes.size()) {
            const ui_kit::ReconciledNode& rn = rnodes[i];
            dst.scroll_y = rn.scroll_offset_y;
            dst.style.split_ratio = rn.split_ratio;
            dst.checked = rn.open_or_checked;
            if (!rn.label.empty()) dst.label = std::string(rn.label);
            if (!rn.value.empty()) dst.text = std::string(rn.value);
        }
        if (dst.kind == window::WidgetKind::KnightRider) {
            dst.cursor_agents = static_cast<std::uint32_t>(std::max(1.0f, src.metric_b));
        } else if (dst.kind == window::WidgetKind::Meter) {
            dst.meter_value = 0.82f;
        }
        const std::uint32_t parent =
            (src.parent_idx < i && src.parent_idx < mapped.size())
                ? mapped[src.parent_idx]
                : window::kInvalidNode;
        mapped[i] = tree.add_node(std::move(dst), parent);
    }
    if (!extra_status.empty() && mapped[0] != window::kInvalidNode) {
        window::WidgetNode badge{};
        badge.kind = window::WidgetKind::Badge;
        apply_tone_style(ui_kit::Tone::Accent, accent_rgba, badge.style);
        badge.label = extra_status;
        (void)tree.add_node(std::move(badge), mapped[0]);
    }
    return tree;
}

// Display name for the AI session: admin seat from nexus-config/ais.json, else the first AI.
// A missing file yields no name. A present file that is not the ais.json shape yields no name.
struct RosterScan {
    std::string_view s;
    std::size_t i = 0;
    bool ok = true;

    void skip() {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    }
    bool peek(char c) {
        skip();
        return i < s.size() && s[i] == c;
    }
    bool eat(char c) {
        skip();
        if (i < s.size() && s[i] == c) {
            ++i;
            return true;
        }
        ok = false;
        return false;
    }
    bool literal(std::string_view w) {
        skip();
        if (s.substr(i, w.size()) != w) {
            ok = false;
            return false;
        }
        i += w.size();
        return true;
    }
    std::string parse_string() {
        if (!eat('"')) return {};
        std::string out;
        while (ok && i < s.size()) {
            const char c = s[i++];
            if (c == '"') return out;
            if (c == '\\') {
                if (i >= s.size()) {
                    ok = false;
                    return {};
                }
                const char e = s[i++];
                if (e == '"' || e == '\\' || e == '/') out.push_back(e);
                else if (e == 'n') out.push_back('\n');
                else if (e == 't') out.push_back('\t');
                else {
                    ok = false;
                    return {};
                }
            } else if (static_cast<unsigned char>(c) < 0x20) {
                ok = false;
                return {};
            } else {
                out.push_back(c);
            }
        }
        ok = false;
        return {};
    }
    void skip_value();
    void skip_object() {
        if (!eat('{')) return;
        if (peek('}')) {
            eat('}');
            return;
        }
        while (ok) {
            (void)parse_string();
            if (!eat(':')) return;
            skip_value();
            if (peek('}')) {
                eat('}');
                return;
            }
            if (!eat(',')) return;
        }
    }
    void skip_array() {
        if (!eat('[')) return;
        if (peek(']')) {
            eat(']');
            return;
        }
        while (ok) {
            skip_value();
            if (peek(']')) {
                eat(']');
                return;
            }
            if (!eat(',')) return;
        }
    }
};

void RosterScan::skip_value() {
    skip();
    if (!ok || i >= s.size()) {
        ok = false;
        return;
    }
    const char c = s[i];
    if (c == '{') skip_object();
    else if (c == '[') skip_array();
    else if (c == '"') (void)parse_string();
    else if (c == 't') literal("true");
    else if (c == 'f') literal("false");
    else if (c == 'n') literal("null");
    else if (c == '-' || (c >= '0' && c <= '9')) {
        if (c == '-') ++i;
        while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '+' || s[i] == '-')) ++i;
    } else {
        ok = false;
    }
}

std::string roster_display_name(std::string_view text) {
    RosterScan scan{text, 0, true};
    if (!scan.eat('{')) return {};
    std::vector<std::string> names;
    std::vector<int> admin;
    bool saw_list = false;
    if (scan.peek('}')) return {};
    while (scan.ok) {
        const std::string key = scan.parse_string();
        if (!scan.eat(':')) return {};
        if ((key == "ais" || key == "friends") && !saw_list && scan.peek('[')) {
            saw_list = true;
            if (!scan.eat('[')) return {};
            if (!scan.peek(']')) {
                while (scan.ok) {
                    if (!scan.peek('{')) return {};
                    if (!scan.eat('{')) return {};
                    std::string name;
                    int mark = -1;
                    if (!scan.peek('}')) {
                        while (scan.ok) {
                            const std::string field = scan.parse_string();
                            if (!scan.eat(':')) return {};
                            if (field == "name" && scan.peek('"')) name = scan.parse_string();
                            else if (field == "admin" && (scan.peek('t') || scan.peek('f'))) {
                                const bool is_true = scan.peek('t');
                                scan.skip_value();
                                mark = is_true ? 1 : 0;
                            } else {
                                scan.skip_value();
                            }
                            if (scan.peek('}')) break;
                            if (!scan.eat(',')) return {};
                        }
                    }
                    if (!scan.eat('}')) return {};
                    if (name.empty() || name.find('/') != std::string::npos || name.find("..") != std::string::npos) return {};
                    names.push_back(std::move(name));
                    admin.push_back(mark);
                    if (scan.peek(']')) break;
                    if (!scan.eat(',')) return {};
                }
            }
            if (!scan.eat(']')) return {};
        } else {
            scan.skip_value();
        }
        if (scan.peek('}')) break;
        if (!scan.eat(',')) return {};
    }
    if (!scan.eat('}') || !scan.ok || !saw_list) return {};
    scan.skip();
    if (scan.i != scan.s.size()) return {};
    bool any = false;
    for (int m : admin) if (m == 1) any = true;
    if (any) {
        for (std::size_t n = 0; n < names.size(); ++n) if (admin[n] == 1) return names[n];
    }
    if (!names.empty() && admin[0] != 0) return names[0];
    if (!names.empty()) return names[0];
    return {};
}

std::string configured_session_name(const EffectiveConfig& cfg) {
    std::vector<std::string> roots;
    const std::string engine_state = env_or_empty("NEXUS_ENGINE_STATE_DIR");
    if (!engine_state.empty()) roots.push_back(engine_state);
    const std::string app_root = env_or_empty("NEXUS_APP_ROOT");
    if (!app_root.empty()) {
        std::filesystem::path root(app_root);
        if (root.filename() == "core") roots.push_back(root.parent_path().string());
        else roots.push_back(app_root);
    }
    if (!cfg.app_dir.empty()) roots.push_back(cfg.app_dir);
    for (const std::string& root : roots) {
        const std::filesystem::path ais = std::filesystem::path(root) / "nexus-config" / "ais.json";
        std::error_code ec;
        if (!std::filesystem::is_regular_file(ais, ec)) continue;
        std::string text;
        if (!read_text_file(ais, text)) return {};
        return roster_display_name(text);
    }
    return {};
}

class BridgeWindowSession final : public app::runtime::AppHandler {
public:
    BridgeWindowSession(
        app::runtime::AppHost& host,
        const core::platform::Handle& conn,
        EffectiveConfig cfg,
        std::uint32_t init_w,
        std::uint32_t init_h,
        float init_scale)
        : host_(host),
          conn_(conn),
          cfg_(std::move(cfg)),
          width_px_(init_w > 0 ? init_w : 960u),
          height_px_(init_h > 0 ? init_h : 640u),
          scale_(init_scale > 0.0f ? init_scale : 1.0f),
          shell_(window::ChromeConfig{}, window::PlatformAuthKind::AppleLocalAuthentication, 600.0, false),
          starlark_host_(cap_host_),
          panel_("bridge.workspace", "nexus_bridge_panel.star", "view"),
          surface_(make_surface_bridge()) {
        shell_.set_viewport(
            window::FormFactor::Desktop,
            static_cast<float>(width_px_) / scale_,
            static_cast<float>(height_px_) / scale_);
        const std::string ai_name = configured_session_name(cfg_);
        if (!ai_name.empty()) {
            if (shell_.open_ai_named_session(1u, 1001u, ai_name, cfg_.build_tag).is_ok()) {
                (void)shell_.select_tab(1u, 0.0);
            }
        }
        handover_state_.hide_when_apps_open = {"com.blacktree.Quicksilver"};
        overlay_.set_hide_when_apps_open(handover_state_.hide_when_apps_open);
        load_starlark_bundle();
    }

    bool init_surface(std::string& err) {
        return surface_ && surface_->init(width_px_, height_px_, err);
    }

    core::platform::Status on_handover(
        std::uint64_t generation,
        const std::vector<std::uint8_t>& payload) override {
        if (payload.empty()) return core::platform::Status{};
        AppWindowBridgeHandover parsed{};
        if (!decode_bridge_handover(payload.data(), payload.size(), parsed)) {
            return core::platform::Status{
                core::platform::Code::invalid,
                0,
                "bridge window: invalid AppWindowBridgeHandover envelope"};
        }
        handover_state_ = std::move(parsed);
        handover_state_.generation = generation;
        if (!handover_state_.window_shell_bytes.empty()) {
            const auto st = shell_.restore_handover(handover_state_.window_shell_bytes);
            if (!st.is_ok()) {
                return core::platform::Status{core::platform::Code::invalid, 0, st.message()};
            }
        }
        if (!handover_state_.ui_kit_bytes.empty()) {
            std::string uerr;
            if (!panel_.local_state().restore_handover(handover_state_.ui_kit_bytes, uerr)) {
                return core::platform::Status{core::platform::Code::invalid, 0, uerr};
            }
        }
        for (const auto& kv : handover_state_.transcripts) {
            auto& tr = shell_.transcript_for_session(kv.first);
            tr.clear();
            for (const auto& entry : kv.second) {
                if (entry.from_person) tr.append_person_message(entry.text);
                else tr.append_command_notice(entry.text, entry.answer);
            }
        }
        overlay_.restore_state(
            handover_state_.overlay_visible,
            handover_state_.overlay_keyed,
            handover_state_.overlay_alpha,
            handover_state_.overlay_zoom,
            handover_state_.hide_when_apps_open);
        has_presented_initial_ = false;
        return core::platform::Status{};
    }

    core::platform::Status on_heartbeat(const core::interface::Heartbeat& beat) override {
        return host_.send_heartbeat(conn_, beat.round);
    }

    core::platform::Status on_frame_tick(const core::interface::FrameTick& tick) override {
        if (tick.width_px > 0 && tick.height_px > 0 &&
            (tick.width_px != width_px_ || tick.height_px != height_px_)) {
            width_px_ = tick.width_px;
            height_px_ = tick.height_px;
            scale_ = tick.scale > 0.0f ? tick.scale : 1.0f;
            std::string rerr;
            if (surface_ && !surface_->resize(width_px_, height_px_, rerr)) {
                return core::platform::Status{core::platform::Code::os, 0, rerr};
            }
            shell_.set_viewport(
                window::FormFactor::Desktop,
                static_cast<float>(width_px_) / scale_,
                static_cast<float>(height_px_) / scale_);
        }
        return render_and_submit(tick.frame_number == 0 ? ++frame_seq_ : tick.frame_number);
    }

    core::platform::Status on_input(const core::interface::Input& input) override {
        if (input.kind == core::interface::InputKind::resize &&
            input.width_px > 0 && input.height_px > 0) {
            width_px_ = input.width_px;
            height_px_ = input.height_px;
            scale_ = input.scale > 0.0f ? input.scale : 1.0f;
            std::string rerr;
            if (surface_ && !surface_->resize(width_px_, height_px_, rerr)) {
                return core::platform::Status{core::platform::Code::os, 0, rerr};
            }
            shell_.set_viewport(
                window::FormFactor::Desktop,
                static_cast<float>(width_px_) / scale_,
                static_cast<float>(height_px_) / scale_);
            return render_and_submit(++frame_seq_);
        }

        if (input.kind == core::interface::InputKind::key_down &&
            window::window_key_event(input).key == window::KeyCode::Escape) {
            shell_.end_prompt_history();
        }
        const bool archive_open = shell_.archive_question_open();
        const bool menu_open = archive_open || shell_.active_tab_menu() != window::TabMenuKind::None;
        const bool find_open = shell_.transcript_find_open();
        const OverlayInputAction act = overlay_.route_input(input, menu_open || find_open);
        if (act != OverlayInputAction::DeliverToUi || input.kind == core::interface::InputKind::pointer_cancel ||
            (input.kind == core::interface::InputKind::focus && !input.focused)) {
            shell_.cancel_session_menu_pointer();
            shell_.cancel_prompt_selection();
            shell_.cancel_transcript_drag();
            shell_.clear_composing_text();
        }
        switch (act) {
        case OverlayInputAction::PassToCoreRescue:
            return core::platform::Status{};
        case OverlayInputAction::DismissMenuOrModal:
            if (archive_open) {
                auto ev = window::window_key_event(input);
                ev.key = window::KeyCode::Escape;
                (void)shell_.key_press(ev, static_cast<double>(++frame_seq_) * 0.016);
            } else if (!menu_open && find_open) {
                if (!input.composing && !input.repeated) {
                    (void)shell_.key_press(window::KeyEvent{window::KeyCode::Escape}, static_cast<double>(++frame_seq_) * 0.016);
                }
            } else {
                shell_.close_tab_menu(0);
            }
            break;
        case OverlayInputAction::HiddenByUser:
        case OverlayInputAction::HiddenBySwitcherOrLauncher:
            shell_.cancel_transcript_drag();
            break;
        case OverlayInputAction::ToggledShow:
            break;
        case OverlayInputAction::DeliverToUi: {
            using core::interface::InputKind;
            if (input.kind == InputKind::scroll || input.kind == InputKind::pointer_down ||
                input.kind == InputKind::pointer_move || input.kind == InputKind::pointer_up) {
                if (!overlay_.visible()) break;
                // Use the inverse of the rasterizer's centered overlay transform.
                const float zoom = std::clamp(overlay_.zoom(), 0.5f, 1.5f);
                const float cx = static_cast<float>(width_px_) / scale_ * 0.5f;
                const float cy = static_cast<float>(height_px_) / scale_ * 0.5f;
                const float px = cx + (input.x - cx) / zoom;
                const float py = cy + (input.y - cy) / zoom;
                const double now_sec = static_cast<double>(++frame_seq_) * 0.016;
                if (input.kind == InputKind::scroll) {
                    (void)shell_.scroll_transcript_at(px, py, input.dy / zoom, now_sec);
                } else if (input.kind == InputKind::pointer_down && input.button == 0) {
                    const bool extend = (input.modifiers & core::interface::mod::shift) != 0;
                    (void)shell_.click(px, py, now_sec, extend, true);
                } else if (input.kind == InputKind::pointer_move ||
                           (input.kind == InputKind::pointer_up && input.button == 0)) {
                    const bool released = input.kind == InputKind::pointer_up;
                    if (released) shell_.release_session_menu_pointer(px, py, now_sec);
                    else shell_.move_session_menu_pointer(px, py);
                    if (!shell_.update_transcript_drag(px, py, released, now_sec)) {
                        shell_.move_prompt_selection(px, py, now_sec);
                    }
                    if (released) shell_.cancel_prompt_selection();
                }
            } else if (input.kind == InputKind::key_down) {
                const double now_sec = static_cast<double>(++frame_seq_) * 0.016;
                if (!window::handle_window_clipboard_key(shell_, input, now_sec) && !input.composing) {
                    (void)shell_.key_press(window::window_key_event(input), now_sec);
                }
            } else if (input.kind == InputKind::paste && !shell_.archive_question_open()) {
                if (!input.text.empty()) (void)shell_.insert_committed_text(input.text, static_cast<double>(++frame_seq_) * 0.016);
            } else if (input.kind == core::interface::InputKind::text && !shell_.archive_question_open()) {
                if (input.composing) shell_.update_composing_text(input.text, input.key_code, input.key_sym);
                else (void)shell_.insert_committed_text(input.text, static_cast<double>(++frame_seq_) * 0.016);
            }
            break;
        }
        }
        return render_and_submit(++frame_seq_);
    }

    core::platform::Status on_channel(const core::interface::Channel& ch) override {
        if (ch.op != core::interface::ChannelOp::data) return core::platform::Status{};
        if (ch.name == "echo") {
            core::interface::Channel reply = ch;
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "cutover.set_state") {
            const std::string text(ch.payload.begin(), ch.payload.end());
            std::istringstream iss(text);
            std::string key;
            while (iss >> key) {
                if (key == "filter") iss >> handover_state_.views_filter;
                else if (key == "card") iss >> handover_state_.views_selected_card;
                else if (key == "scroll") iss >> handover_state_.views_scroll_y;
                else if (key == "draft") {
                    std::string val;
                    std::getline(iss, val);
                    if (!val.empty() && val[0] == ' ') val.erase(val.begin());
                    auto& d = shell_.draft_for_session(1001u);
                    d.text = val;
                    d.selection_anchor = d.caret = d.text.size();
                }
            }
            panel_.local_state().set_filter("ws.filter", handover_state_.views_filter);
            panel_.local_state().set_selected("ws.card", handover_state_.views_selected_card);
            panel_.local_state().set_scroll("ws.root", handover_state_.views_scroll_y);
            return render_and_submit(++frame_seq_);
        }
        if (ch.name == "nexus.runtime.snapshot") {
            core::interface::Channel reply{};
            reply.op = core::interface::ChannelOp::data;
            reply.id = ch.id;
            reply.name = ch.name;
            reply.payload = build_handover_blob();
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "nexus.runtime.drain") {
            if (core::platform::Status ds = host_.begin_drain(); !ds.ok()) return ds;
            if (core::platform::Status fs = host_.flush_channels(conn_); !fs.ok()) return fs;
            const std::vector<std::uint8_t> payload = build_handover_blob();
            return host_.emit_handover(conn_, handover_state_.generation + 1u, payload);
        }
        return core::platform::Status{};
    }

    core::platform::Status on_build_handover(std::vector<std::uint8_t>& out_payload) override {
        out_payload = build_handover_blob();
        return core::platform::Status{};
    }

    core::platform::Status present_initial_if_needed() {
        if (has_presented_initial_) return core::platform::Status{};
        has_presented_initial_ = true;
        return render_and_submit(++frame_seq_);
    }

private:
    void load_starlark_bundle() {
        std::vector<starlark::ModuleSource> mods;
        bool loaded_real_prelude = false;
        if (!cfg_.repo_root.empty()) {
            const std::filesystem::path rroot(cfg_.repo_root);
            const std::filesystem::path pdir = rroot / "scripts" / "prelude";
            if (std::filesystem::exists(pdir / "ui.star")) {
                std::vector<std::filesystem::path> files;
                for (const auto& e : std::filesystem::directory_iterator(pdir)) {
                    if (e.is_regular_file() && e.path().extension() == ".star") files.push_back(e.path());
                }
                std::sort(files.begin(), files.end());
                for (const auto& f : files) {
                    std::string src;
                    if (read_text_file(f, src)) {
                        mods.push_back(starlark::ModuleSource{f.filename().string(), std::move(src)});
                    }
                }
                loaded_real_prelude = !mods.empty();
            }
            for (const char* rel : {
                     "scripts/views/ui_dsl.star",
                     "scripts/views/theme.star",
                     "scripts/views/workspace.star",
                     "scripts/sprint/schema.star"}) {
                std::string src;
                if (read_text_file(rroot / rel, src)) {
                    mods.push_back(starlark::ModuleSource{rel, std::move(src)});
                    if (std::strcmp(rel, "scripts/views/workspace.star") == 0) has_views_workspace_ = true;
                    if (std::strcmp(rel, "scripts/sprint/schema.star") == 0) has_sprint_schema_ = true;
                }
            }
        }
        if (!loaded_real_prelude) {
            mods.push_back(starlark::ModuleSource{"testing.star", kEmbeddedTestingStar});
            mods.push_back(starlark::ModuleSource{"ui.star", kEmbeddedUiStar});
            has_views_workspace_ = false;
            has_sprint_schema_ = false;
        }
        mods.push_back(starlark::ModuleSource{"nexus_bridge_panel.star", kBridgePanelStar});
        const auto res = starlark_host_.load_modules(mods);
        starlark_ready_ = res.ok;
        if (!res.ok) has_views_workspace_ = false;
        panel_.reserve_steady_state();
    }

    std::vector<std::uint8_t> build_handover_blob() {
        AppWindowBridgeHandover env = handover_state_;
        env.window_shell_bytes = shell_.save_handover();
        env.ui_kit_bytes = panel_.local_state().save_handover();
        env.transcripts[1001u] = shell_.transcript_for_session(1001u).committed_entries();
        env.overlay_visible = overlay_.visible();
        env.overlay_keyed = overlay_.keyed();
        env.overlay_alpha = overlay_.alpha();
        env.overlay_zoom = overlay_.zoom();
        env.hide_when_apps_open = overlay_.hide_when_apps_open();
        return encode_bridge_handover(env);
    }

    core::platform::Status render_and_submit(std::uint64_t seq) {
        overlay_.step_curve(1.0 / 60.0);
        std::string view_badge = cfg_.build_tag;
        if (starlark_ready_) {
            const auto& tabs = shell_.tab_strip();
            const auto* active = tabs.find_tab(tabs.active_tab_id());
            std::ostringstream ctx;
            ctx << "{\"viewport\":{\"width\":" << (static_cast<float>(width_px_) / scale_)
                << ",\"height\":" << (static_cast<float>(height_px_) / scale_) << "}"
                << ",\"build_tag\":\"" << json_escape(cfg_.build_tag) << "\""
                << ",\"selected_card\":\"" << json_escape(handover_state_.views_selected_card) << "\""
                << ",\"filter\":\"" << json_escape(handover_state_.views_filter) << "\""
                << ",\"overlay_visible\":" << (overlay_.visible() ? "true" : "false")
                << ",\"ai_transcript\":" << (active && active->group == window::TabGroup::Ai ? "true" : "false")
                << ",\"frame_seq\":" << seq << "}";
            (void)panel_.evaluate(starlark_host_, ctx.str(), ui_kit::LockedUiPolicy{}, static_cast<float>(height_px_) / scale_);
            if (has_views_workspace_) {
                const auto ws = starlark_host_.call(
                    "scripts/views/workspace.star",
                    "render_workspace",
                    "[{\"tabs\":[],\"active_tab_id\":0,\"viewport_width\":" +
                        std::to_string(static_cast<int>(static_cast<float>(width_px_) / scale_)) +
                        "},[],false,\"\",{}]");
                if (ws.ok) {
                    view_badge += has_sprint_schema_ ? " S3+S9" : " S3";
                }
            }
        }
        shell_.set_panel_tree(0u, build_widget_tree_from_ui(panel_, cfg_.accent_rgba, view_badge));
        const window::RenderedFrame rendered = shell_.render_active_frame(seq);

        std::uint32_t slot = 0;
        std::uint8_t* dst = nullptr;
        std::uint32_t stride = 0;
        std::string serr;
        if (!surface_->acquire_write_slot(slot, dst, stride, serr)) {
            return core::platform::Status{core::platform::Code::os, 0, serr};
        }
        RasterOverlayParams rop{};
        rop.visible = overlay_.visible();
        rop.alpha = overlay_.alpha();
        rop.zoom = overlay_.zoom();
        rop.accent_rgba = cfg_.accent_rgba;
        rasterize_frame_bgra8(rendered, width_px_, height_px_, scale_, rop, dst, stride);

        core::interface::Surface meta{};
        core::platform::Handle handle{};
        if (!surface_->commit_and_export(slot, seq, scale_, meta, handle, serr)) {
            return core::platform::Status{core::platform::Code::os, 0, serr};
        }
        return host_.submit_surface(conn_, meta, std::move(handle));
    }

    app::runtime::AppHost& host_;
    const core::platform::Handle& conn_;
    EffectiveConfig cfg_;
    std::uint32_t width_px_ = 960;
    std::uint32_t height_px_ = 640;
    float scale_ = 1.0f;
    window::WindowShell shell_;
    starlark::CapabilityHost cap_host_;
    starlark::StarlarkHost starlark_host_;
    ui_kit::UiPanelRuntime panel_;
    OverlayController overlay_;
    std::unique_ptr<SurfaceBridge> surface_;
    AppWindowBridgeHandover handover_state_;
    std::uint64_t frame_seq_ = 0;
    bool starlark_ready_ = false;
    bool has_views_workspace_ = false;
    bool has_sprint_schema_ = false;
    bool has_presented_initial_ = false;
};

class BridgeServerSession final : public app::runtime::AppHandler {
public:
    BridgeServerSession(
        app::runtime::AppHost& host,
        const core::platform::Handle& conn,
        EffectiveConfig cfg)
        : host_(host), conn_(conn), cfg_(std::move(cfg)) {}

    core::platform::Status on_handover(
        std::uint64_t generation,
        const std::vector<std::uint8_t>& payload) override {
        last_generation_ = generation;
        last_handover_ = payload;
        return core::platform::Status{};
    }

    core::platform::Status on_heartbeat(const core::interface::Heartbeat& beat) override {
        return host_.send_heartbeat(conn_, beat.round);
    }

    core::platform::Status on_frame_tick(const core::interface::FrameTick& tick) override {
        return host_.send_heartbeat(conn_, tick.frame_number);
    }

    core::platform::Status on_channel(const core::interface::Channel& ch) override {
        if (ch.op != core::interface::ChannelOp::data) return core::platform::Status{};
        if (ch.name == "echo" || ch.name == "cutover.ping") {
            core::interface::Channel reply = ch;
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "cutover.status") {
            core::interface::Channel reply{};
            reply.op = core::interface::ChannelOp::data;
            reply.id = ch.id;
            reply.name = ch.name;
            const std::string s = "version=" + cfg_.version + " tag=" + cfg_.build_tag;
            reply.payload.assign(s.begin(), s.end());
            return host_.send_channel(conn_, reply);
        }
        if (ch.name == "nexus.runtime.drain") {
            if (core::platform::Status ds = host_.begin_drain(); !ds.ok()) return ds;
            if (core::platform::Status fs = host_.flush_channels(conn_); !fs.ok()) return fs;
            const std::vector<std::uint8_t>& out_payload = !ch.payload.empty() ? ch.payload : last_handover_;
            return host_.emit_handover(conn_, last_generation_ + 1u, out_payload);
        }
        return core::platform::Status{};
    }

private:
    app::runtime::AppHost& host_;
    const core::platform::Handle& conn_;
    EffectiveConfig cfg_;
    std::uint64_t last_generation_ = 0;
    std::vector<std::uint8_t> last_handover_;
};

void write_opt_err(NexusAppRunOptions* options, const std::string& msg) {
    if (!options) return;
    const std::size_t n = (std::min)(sizeof(options->error_buf) - 1, msg.size());
    if (n > 0) std::memcpy(options->error_buf, msg.data(), n);
    options->error_buf[n] = '\0';
}

int run_app_side(
    core::interface::Side side,
    NexusAppRunOptions* options,
    const BridgeBuildVariant& variant,
    const char* arg_app_dir = nullptr,
    const char* arg_repo_root = nullptr,
    std::uint32_t init_w = 960u,
    std::uint32_t init_h = 640u,
    float init_scale = 1.0f) {
    if (!options) return static_cast<int>(core::platform::Code::invalid);
    options->error_buf[0] = '\0';
    if (options->struct_size < sizeof(NexusAppRunOptions) ||
        options->abi_version != NEXUS_APP_ABI_VERSION ||
        options->connection_handle == core::platform::invalid_handle) {
        write_opt_err(options, "libnexus_application: invalid NexusAppRunOptions");
        return static_cast<int>(core::platform::Code::invalid);
    }

    EffectiveConfig cfg = resolve_config(variant, arg_app_dir, arg_repo_root);
    if (cfg.fault_mode == "crash_start") {
        write_opt_err(options, "injected crash_start fault");
        return 13;
    }

    NexusAppManifest manifest_buf{};
    app::runtime::HostConfig hcfg{};
    hcfg.side = side;
    if (core::platform::Status ms = app::runtime::manifest_from_c(bridge_manifest(variant, manifest_buf), hcfg.manifest); !ms.ok()) {
        write_opt_err(options, ms.what);
        return static_cast<int>(ms.code);
    }
    hcfg.require_handover = (options->flags & NEXUS_APP_FLAG_EXPECT_HANDOVER) != 0u;
    hcfg.expected_held = options->expected_held;
    hcfg.heartbeat_timeout_ms = options->heartbeat_timeout_ms;

    BorrowedHandle borrowed(options->connection_handle);
    app::runtime::AppHost host(hcfg);

    if (core::platform::Status hs = host.handshake(borrowed.handle); !hs.ok()) {
        write_opt_err(options, hs.what);
        return static_cast<int>(hs.code);
    }

    if (side == core::interface::Side::server) {
        BridgeServerSession server(host, borrowed.handle, cfg);
        while (!host.can_mark_ready()) {
            if (core::platform::Status rs = host.recv_once(borrowed.handle, server); !rs.ok()) {
                write_opt_err(options, rs.what);
                return static_cast<int>(rs.code);
            }
        }

        if (core::platform::Status ms = host.mark_ready(borrowed.handle, cfg.build_tag); !ms.ok()) {
            write_opt_err(options, ms.what);
            return static_cast<int>(ms.code);
        }
        while (host.phase() == app::runtime::AppPhase::ready || host.phase() == app::runtime::AppPhase::draining) {
            core::platform::Status rs = host.recv_once(borrowed.handle, server);
            if (!rs.ok()) {
                if (rs.code == core::platform::Code::closed && host.phase() == app::runtime::AppPhase::closed) return 0;
                write_opt_err(options, rs.what);
                return static_cast<int>(rs.code);
            }
        }
        return 0;
    }

    BridgeWindowSession window(host, borrowed.handle, cfg, init_w, init_h, init_scale);
    std::string serr;
    if (!window.init_surface(serr)) {
        write_opt_err(options, serr);
        return static_cast<int>(core::platform::Code::os);
    }
    while (!host.can_mark_ready()) {
        if (core::platform::Status rs = host.recv_once(borrowed.handle, window); !rs.ok()) {
            write_opt_err(options, rs.what);
            return static_cast<int>(rs.code);
        }
    }
    if (core::platform::Status ms = host.mark_ready(borrowed.handle, cfg.build_tag); !ms.ok()) {
        write_opt_err(options, ms.what);
        return static_cast<int>(ms.code);
    }
    if (core::platform::Status ps = window.present_initial_if_needed(); !ps.ok()) {
        write_opt_err(options, ps.what);
        return static_cast<int>(ps.code);
    }
    if (cfg.fault_mode == "crash_probation") {
        std::this_thread::sleep_for(std::chrono::milliseconds(90));
        write_opt_err(options, "injected window crash_probation fault during probation");
        return 13;
    }
    while (host.phase() == app::runtime::AppPhase::ready || host.phase() == app::runtime::AppPhase::draining) {
        core::platform::Status rs = host.recv_once(borrowed.handle, window);
        if (!rs.ok()) {
            if (rs.code == core::platform::Code::closed && host.phase() == app::runtime::AppPhase::closed) return 0;
            write_opt_err(options, rs.what);
            return static_cast<int>(rs.code);
        }
    }
    return 0;
}

const BridgeBuildVariant& default_v2_variant() noexcept {
    static const BridgeBuildVariant kDef{"2.0.0", "v2.0.0-bridge", 0x58A6FFFFu, false};
    return kDef;
}

int api_v2_run_window(const NexusAppLaunchArgs* args) {
    if (!args) return 2;
    NexusAppRunOptions opts{};
    opts.struct_size = static_cast<std::uint32_t>(sizeof(opts));
    opts.abi_version = NEXUS_APP_ABI_VERSION;
    opts.connection_handle = static_cast<core::platform::native_handle>(args->connection_fd);
    return run_app_side(
        core::interface::Side::window,
        &opts,
        default_v2_variant(),
        args->app_dir,
        args->repo_root,
        args->initial_width_px,
        args->initial_height_px,
        args->initial_scale);
}

int api_v2_run_server(const NexusAppLaunchArgs* args) {
    if (!args) return 2;
    NexusAppRunOptions opts{};
    opts.struct_size = static_cast<std::uint32_t>(sizeof(opts));
    opts.abi_version = NEXUS_APP_ABI_VERSION;
    opts.connection_handle = static_cast<core::platform::native_handle>(args->connection_fd);
    return run_app_side(
        core::interface::Side::server,
        &opts,
        default_v2_variant(),
        args->app_dir,
        args->repo_root);
}

} // namespace

const NexusAppManifest* bridge_manifest(const BridgeBuildVariant& variant, NexusAppManifest& manifest) {
    static constexpr std::uint32_t kRead[] = {1u, 2u};
    static constexpr std::uint32_t kWrite[] = {1u};
    manifest = NexusAppManifest{};
    manifest.struct_size = static_cast<std::uint32_t>(sizeof(NexusAppManifest));
    manifest.abi_version = NEXUS_APP_ABI_VERSION;
    manifest.core_major = core::interface::kInterfaceMajor;
    manifest.core_min_minor = 0;
    manifest.core_minor = core::interface::kInterfaceMinor;
    manifest.schema_build = core::interface::schema_build();
    manifest.app_version = variant.version ? variant.version : "2.0.0";
    manifest.record_versions_read = kRead;
    manifest.record_versions_read_count = sizeof(kRead) / sizeof(kRead[0]);
    manifest.record_versions_written = kWrite;
    manifest.record_versions_written_count = sizeof(kWrite) / sizeof(kWrite[0]);
    manifest.record_write = 1u;
    return &manifest;
}

int bridge_run_server(NexusAppRunOptions* options, const BridgeBuildVariant& variant) {
    return run_app_side(core::interface::Side::server, options, variant);
}

int bridge_run_window(NexusAppRunOptions* options, const BridgeBuildVariant& variant) {
    return run_app_side(core::interface::Side::window, options, variant);
}

const NexusApplicationApiV2* bridge_api_v2(const BridgeBuildVariant&) {
    static const NexusApplicationApiV2 kApi{
        kApplicationAbiMagic,
        kApplicationAbiVersion,
        core::interface::kInterfaceMajor,
        core::interface::kInterfaceMinor,
        &api_v2_run_window,
        &api_v2_run_server,
    };
    return &kApi;
}

int bridge_probation_health(int in_probation, const BridgeBuildVariant& variant) {
    if (in_probation != 0 && variant.crash_probation) return 13;
    return 0;
}

} // namespace nexus::app::application
