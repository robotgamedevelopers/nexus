// v1.0.80 src/model.cpp remove_at and move_to_group. Synthetic tabs only.
#include "app/engine/window_actions.h"
#include "app/engine/window_state.h"
#include "app/starlark/json_lite.h"
#include "app/starlark/starlark.h"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>

namespace {
using namespace nexus::app;
using window::TabGroup;
using window::WindowShell;

bool open_tab(WindowShell& shell, std::uint64_t id, TabGroup group) {
    window::TabState tab;
    tab.tab_id = id;
    tab.session_id = id * 10;
    tab.group = group;
    tab.title = std::to_string(id);
    return shell.open_tab(tab).is_ok();
}

int close_history(WindowShell& shell) {
    for (std::uint64_t id = 1; id <= 3; ++id) {
        if (!open_tab(shell, id, TabGroup::Terminal)) return 2;
    }
    if (!shell.select_tab(1, 1.0).is_ok() || !shell.select_tab(2, 2.0).is_ok() ||
        !shell.close_tab(2, 3.0).is_ok()) return 2;
    const auto active = shell.tab_strip().active_tab_id();
    if (active == 1) return 0;
    std::cerr << "After selecting 1 then 2 and closing 2, expected previous tab 1, got " << active << '\n';
    return 1;
}

int group_drop(WindowShell& shell) {
    if (!open_tab(shell, 1, TabGroup::Ai) || !open_tab(shell, 2, TabGroup::Terminal) ||
        !open_tab(shell, 3, TabGroup::Terminal)) return 2;

    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game(capabilities);
    const auto loaded = game.load_game_tree(std::filesystem::current_path().string());
    if (!loaded.ok) {
        std::cerr << loaded.error << '\n';
        return 2;
    }
    const std::string layer = R"({"tab_groups":[{"id":"drafts","types":["ai"]},
        {"id":"review","types":["terminal"],"accepts_from":["drafts"]}]})";
    const auto state = [&] { return engine::window_state_json({shell, nullptr, 960.0f, 600.0f}); };
    const auto groups = [&]() -> std::string {
        const auto shown = game.call("scripts/views/window_tabs.star", "in_groups", "[" + state() + "," + layer + "]");
        namespace jl = nexus::starlark::detail;
        jl::JsonValue root;
        std::string error, order;
        if (!shown.ok || !jl::parse_json(shown.result_json, root, error)) {
            std::cerr << shown.error << error << '\n';
            return {};
        }
        const auto& tabs = root.as_object()->at("tabs");
        for (const auto& tab : *tabs.as_object()->at("tabs").as_array()) {
            const auto& fields = *tab.as_object();
            order += *fields.at("group").as_string() + "/" + *fields.at("id").as_string() + " ";
        }
        return order;
    };
    const auto before = groups();
    if (before != "drafts/1 review/2 review/3 ") {
        std::cerr << "Unexpected initial groups: " << before << '\n';
        return 2;
    }
    const std::string drop = R"({"kind":"tab_received","strip":"tabs:review","id":"1","to":1})";
    const auto actions = game.call("scripts/views/window.star", "event", "[" + state() + "," + drop + "," + layer + "]");
    if (!actions.ok) {
        std::cerr << actions.error << '\n';
        return 2;
    }
    const auto result = engine::run_window_actions({shell}, actions.result_json);
    const auto after = groups();
    if (after == "review/2 review/1 review/3 ") return 0;
    for (const auto& why : result.refused) std::cerr << why << '\n';
    std::cerr << "Expected review/2 review/1 review/3, got " << after << '\n';
    return 1;
}
}  // namespace

int main(int argc, char** argv) {
    WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
    if (argc == 2 && std::string(argv[1]) == "close") return close_history(shell);
    if (argc == 2 && std::string(argv[1]) == "drop") return group_drop(shell);
    return 2;
}
