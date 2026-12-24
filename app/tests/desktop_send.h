#pragma once

#include "app/engine/engine.h"

#include <stdexcept>

namespace nexus::app::test {

// What was typed goes: Enter holds it, and Enter again, on the empty prompt, sends what is held (docs/ui-configuration.md,
// "Prompt controls"); a command runs on the first. `enter` is a plain Enter's press.
inline void send_with_enter(engine::UnifiedWindowEngine& window, const core::interface::Input& enter) {
    window.route_input(enter);
    const auto sid = window.shell().focused_composer_session();
    const auto& drafts = window.shell().composer_drafts();
    if (const auto held = drafts.find(sid); held != drafts.end() && !held->second.held_text.empty()) window.route_input(enter);
    // The window sends a command only once its composer checkpoint thread has written it.
    if (!window.flush_composer_checkpoint_for_test().ok()) throw std::runtime_error("the composer checkpoint was not written");
}

}  // namespace nexus::app::test
