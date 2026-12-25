// The kinds of node the engine draws: one line each, and its header above.
#include "box.h"
#include "bubble.h"
#include "card.h"
#include "controls.h"
#include "drop_menu.h"
#include "element.h"
#include "help_sheet.h"
#include "html_page.h"
#include "label.h"
#include "legacy.h"
#include "prompt.h"
#include "reply.h"
#include "stamp.h"
#include "scanner.h"
#include "selector.h"
#include "tab_row.h"
#include "tab_strip.h"
#include "transcript.h"
#include "text_field.h"
#include "terminal.h"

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
    {"bubble", make_bubble},
    {"transcript", make_transcript},
    {"text_field", make_text_field},
    {"drop_menu", make_drop_menu},
    {"html_page", make_html_page},
    {"terminal", make_terminal},
    {"legacy", make_legacy},
    {"prompt", make_prompt},
    {"stamp", make_stamp},
    {"reply", make_reply},
    {"scanner", make_scanner},
    {"card", make_card},
    {"selector", make_selector},
    {"secret_field", make_secret_field},
    {"secret_held", make_secret_held},
    {"help_sheet", make_help_sheet},
};

}  // namespace

MakeElement find_element_kind(std::string_view kind) {
    for (const auto& known : kKinds) {
        if (known.name == kind) return known.make;
    }
    return nullptr;
}

}  // namespace nexus::app::window_prax
