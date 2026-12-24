// The kinds of node the engine draws: one line each, and its header above.
#include "box.h"
#include "bubble.h"
#include "controls.h"
#include "element.h"
#include "label.h"
#include "legacy.h"
#include "prompt.h"
#include "reply.h"
#include "stamp.h"
#include "scanner.h"
#include "tab_strip.h"
#include "transcript.h"
#include "text_field.h"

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
    {"tab_strip", make_tab_strip},
    {"bubble", make_bubble},
    {"transcript", make_transcript},
    {"text_field", make_text_field},
    {"legacy", make_legacy},
    {"prompt", make_prompt},
    {"stamp", make_stamp},
    {"reply", make_reply},
    {"scanner", make_scanner},
};

}  // namespace

MakeElement find_element_kind(std::string_view kind) {
    for (const auto& known : kKinds) {
        if (known.name == kind) return known.make;
    }
    return nullptr;
}

}  // namespace nexus::app::window_prax
