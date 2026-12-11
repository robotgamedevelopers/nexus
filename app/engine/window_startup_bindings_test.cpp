#include "engine/engine.h"
#include "generated_bindings_fallback.h"
#include "starlark/json_lite.h"

#include <chrono>
#include <cstdio>
#if !defined(_WIN32)
#include <unistd.h>
#endif
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

namespace {

using namespace nexus::app::engine;
using namespace nexus::app::window;

void check_impl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
        std::abort();
    }
}

#define CHECK(cond) check_impl((cond), #cond, __LINE__)

KeyEvent make_cmd(KeyCode kc, bool shift = false, bool mac = true) {
    KeyEvent ev{};
    ev.key = kc;
    ev.super_or_cmd = mac;
    ev.ctrl = !mac;
    ev.shift = shift;
    ev.mac_mode = mac;
    return ev;
}

void verify_all_shortcuts(WindowShell& sh) {
    CHECK(sh.key_press(make_cmd(KeyCode::CharK, false), 1.0).kind == UiActionKind::ShortcutQuickSwitcher);
    CHECK(sh.key_press(make_cmd(KeyCode::CharK, true), 2.0).kind == UiActionKind::ShortcutQuickSwitcher);
    CHECK(sh.key_press(make_cmd(KeyCode::CharF, false), 3.0).kind == UiActionKind::ShortcutFind);
    CHECK(sh.key_press(make_cmd(KeyCode::CharF, true), 4.0).kind == UiActionKind::ShortcutFind);
    CHECK(sh.key_press(make_cmd(KeyCode::CharT, true), 5.0).kind == UiActionKind::ShortcutUndoCloseTab);
    CHECK(sh.key_press(make_cmd(KeyCode::CharT, false), 6.0).kind == UiActionKind::ShortcutNewTerminal);
    CHECK(sh.key_press(make_cmd(KeyCode::CharW, false), 7.0).kind == UiActionKind::ShortcutCloseTab);
    CHECK(sh.key_press(make_cmd(KeyCode::CharW, true), 8.0).kind == UiActionKind::ShortcutCloseTab);
    CHECK(sh.key_press(make_cmd(KeyCode::CharH, false), 9.0).kind == UiActionKind::ShortcutToggleHideMode);
    CHECK(sh.key_press(make_cmd(KeyCode::CharH, true), 10.0).kind == UiActionKind::ShortcutToggleHideMode);
    CHECK(!sh.load_key_bindings_config(R"({"window_keys":{"Command+Escape":"find"}})"));
    CHECK(!sh.load_key_bindings_config(R"({"window_keys":{"Command+H":"quick_switcher"}})"));
    CHECK(sh.key_bindings().matches_dismiss(KeyEvent{KeyCode::Escape, false, false, false, false, true}));
}

std::map<std::string, std::string> extract_str_map(const nexus::starlark::detail::JsonValue& root, const char* key) {
    std::map<std::string, std::string> out;
    const auto* obj = root.as_object();
    CHECK(obj != nullptr);
    const auto it = obj->find(key);
    CHECK(it != obj->end());
    const auto* sub = it->second.as_object();
    CHECK(sub != nullptr);
    for (const auto& kv : *sub) {
        const auto* sv = kv.second.as_string();
        CHECK(sv != nullptr);
        out[kv.first] = *sv;
    }
    return out;
}

}  // namespace

int main() {
    // 1. Fresh UnifiedWindowEngine with NO NEXUS_REPO_ROOT: build-time generated fallback from
    //    game/views/bindings.star must still route every v2 shortcut identically.
    {
        EngineConfig cfg_no_root{};
        UnifiedWindowEngine win_fb(cfg_no_root);
        CHECK(win_fb.open().ok());
        verify_all_shortcuts(win_fb.shell());
    }

    // 2. Fresh UnifiedWindowEngine WITH NEXUS_REPO_ROOT: live Starlark bindings.star::export_config_json()
    //    must route every v2 shortcut AND match kGeneratedBindingsFallbackJson key-for-key!
    {
        EngineConfig cfg{};
        cfg.repo_root = NEXUS_REPO_ROOT;
        UnifiedWindowEngine win(cfg);
        CHECK(win.open().ok());
        verify_all_shortcuts(win.shell());
    }

    // 3. Exact parity check: kGeneratedBindingsFallbackJson == bindings.star::export_config_json().
    {
        nexus::starlark::CapabilityHost caps;
        nexus::starlark::StarlarkHost host(caps);
        const auto rep = host.load_game_tree(NEXUS_REPO_ROOT);
        CHECK(rep.ok);
        const auto exp = host.call("game/views/bindings.star", "export_config_json", "[]");
        CHECK(exp.ok);

        nexus::starlark::detail::JsonValue gen_v, live_v;
        std::string err;
        CHECK(nexus::starlark::detail::parse_json(std::string(kGeneratedBindingsFallbackJson), gen_v, err));
        CHECK(nexus::starlark::detail::parse_json(exp.result_json, live_v, err));
        CHECK(extract_str_map(gen_v, "window_keys") == extract_str_map(live_v, "window_keys"));
        CHECK(extract_str_map(gen_v, "ui_keys") == extract_str_map(live_v, "ui_keys"));
    }

    // 4. Live Starlark reload: removing an unlocked binding from bindings.star must clear it in WindowShell
    //    (instead of leaving the stale binding active), while locked Command+H / Escape remain active.
    {
        namespace fs = std::filesystem;
        const auto stamp = static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count());
#if defined(_WIN32)
        const unsigned long pid = 0ul;
#else
        const unsigned long pid = static_cast<unsigned long>(::getpid());
#endif
        const fs::path tmp_root = fs::temp_directory_path() /
            ("nexus_window_startup_bindings_reload_test_" + std::to_string(pid) + "_" + std::to_string(stamp));
        struct TempDirGuard {
            fs::path path;
            ~TempDirGuard() {
                std::error_code rm_ec;
                fs::remove_all(path, rm_ec);
            }
        } tmp_guard{tmp_root};
        std::error_code ec;
        fs::create_directories(tmp_root / "game", ec);
        CHECK(!ec);
        fs::copy(fs::path(NEXUS_REPO_ROOT) / "game", tmp_root / "game", fs::copy_options::recursive, ec);
        CHECK(!ec);

        EngineConfig cfg_live{};
        cfg_live.repo_root = tmp_root.string();
        UnifiedWindowEngine win(cfg_live);
        CHECK(win.open().ok());
        verify_all_shortcuts(win.shell());
        CHECK(win.shell().key_press(make_cmd(KeyCode::CharF, false), 11.0).kind == UiActionKind::ShortcutFind);

        const fs::path bindings_path = tmp_root / "game" / "views" / "bindings.star";
        std::string src;
        {
            std::ifstream in(bindings_path, std::ios::binary);
            CHECK(in.is_open());
            src.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        }
        const std::string find_line = R"(        {"key": "Command+F", "action": "find", "desc": "Find in view", "listed": True},)";
        const std::size_t pos = src.find(find_line);
        CHECK(pos != std::string::npos);
        std::string removed_src = src;
        removed_src.erase(pos, find_line.size());
        {
            std::ofstream out(bindings_path, std::ios::binary | std::ios::trunc);
            CHECK(out.is_open());
            out.write(removed_src.data(), static_cast<std::streamsize>(removed_src.size()));
            out.flush();
            CHECK(out.good());
        }

        bool changed = false;
        const auto rel = win.reload_starlark_if_changed(&changed);
        CHECK(rel.ok && changed);
        CHECK(win.shell().key_press(make_cmd(KeyCode::CharF, false), 12.0).kind == UiActionKind::None);
        CHECK(win.shell().key_press(make_cmd(KeyCode::CharK, false), 13.0).kind == UiActionKind::ShortcutQuickSwitcher);
        CHECK(win.shell().key_press(make_cmd(KeyCode::CharH, false), 14.0).kind == UiActionKind::ShortcutToggleHideMode);
        CHECK(win.shell().key_bindings().matches_dismiss(KeyEvent{KeyCode::Escape, false, false, false, false, true}));

    }

    std::printf("PASS app_window_startup_bindings_test\n");
    return 0;
}
