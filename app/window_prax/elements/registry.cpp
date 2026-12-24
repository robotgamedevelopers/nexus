// The kinds of node the engine draws: one line each, and its header above.
#include "box.h"
#include "controls.h"
#include "element.h"
#include "html_page.h"
#include "label.h"
#include "legacy.h"
#include "tab_row.h"
#include "tab_strip.h"

namespace nexus::app::window_prax {

namespace {

struct Kind {
    std::string_view name;
    MakeElement make;
};

constexpr Kind kKinds[] = {
    {"panel", make_panel},
    {"row", make_row},
    {"column", make_column},
    {"scroll", make_scroll},
    {"layer", make_layer},
    {"spacer", make_spacer},
    {"label", make_label},
    {"button", make_button},
    {"image", make_image},
    {"tab_row", make_tab_row},
    {"tab_strip", make_tab_strip},
    {"html_page", make_html_page},
    {"legacy", make_legacy},
};

}  // namespace

MakeElement find_element_kind(std::string_view kind) {
    for (const auto& known : kKinds) {
        if (known.name == kind) return known.make;
    }
    return nullptr;
}

}  // namespace nexus::app::window_prax
