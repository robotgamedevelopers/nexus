#include "app/engine/window_state.h"

namespace nexus::app::engine {

namespace {

struct Section {
    const char* name;
    std::string (*make)(const WindowStateInput&);
    bool while_locked;   // whether it is made while the window is locked: only what holds nothing of the conversation
};

// One line a section.
constexpr Section kSections[] = {
    {"window", window_sections::window, true},
    {"lock", window_sections::lock, true},
    {"link", window_sections::link, true},
    {"clock", window_sections::clock, false},
    {"tabs", window_sections::tabs, false},
    {"dashboard", window_sections::dashboard, false},
    {"text", window_sections::text, true},
    {"session", window_sections::session, false},
    {"cursor", window_sections::cursor, false},
    {"prompt", window_sections::prompt, false},
    {"menu", window_sections::menu, false},
    {"picker", window_sections::picker, false},
    {"modal", window_sections::modal, false},
    {"secrets", window_sections::secrets, false},
    {"find", window_sections::find, false},
    {"transcript", window_sections::transcript, false},
    {"terminal", window_sections::terminal, false},
};

}  // namespace

std::string window_state_json(const WindowStateInput& in) {
    const bool locked = !in.shell.client_lock().draws_content();
    std::string out = "{";
    for (const auto& section : kSections) {
        if (locked && !section.while_locked) continue;
        if (out.size() > 1) out += ",";
        out += "\"" + std::string(section.name) + "\":" + section.make(in);
    }
    return out + "}";
}

}  // namespace nexus::app::engine
