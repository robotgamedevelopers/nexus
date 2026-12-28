#include "../v1_json.h"

#include <cstdio>
#include <string_view>

using namespace nexus::app::migration;

int main() {
    // v1.0.80 src/tab_order.cpp formatLayout writes [key, group, detail] rows.
    // Keep two terminals in the same directory with distinct keys and groups.
    constexpr std::string_view layout =
        R"({"version":1,"selected":"terminal:3","tabs":[["ai:ada","ais",""],)"
        R"(["terminal:2","ais","/same"],["terminal:3","terminals","/same"]]})" "\n";
    V1ClientHomeState state;
    const auto status = parse_v1_tab_layout_json(layout, state);
    if (!status.ok()) {
        std::fprintf(stderr, "Expected v1.0.80 formatLayout output to parse, got %s\n", status.message.c_str());
        return 1;
    }
    const auto& tabs = state.layout_tabs;
    if (!state.layout_present || state.layout_selected != "terminal:3" || tabs.size() != 3 ||
        tabs[0].key != "ai:ada" || tabs[0].group != "ais" || !tabs[0].detail.empty() ||
        tabs[1].key != "terminal:2" || tabs[1].group != "ais" || tabs[1].detail != "/same" ||
        tabs[2].key != "terminal:3" || tabs[2].group != "terminals" || tabs[2].detail != "/same") {
        std::fprintf(stderr, "Expected v1 selection and ordered tab keys, groups and details to survive import\n");
        return 1;
    }
    return 0;
}
