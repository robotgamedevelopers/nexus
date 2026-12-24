// The window's input (core/interface/interface.h Input) as Prax's events (pr/app_event.h). Platform translation, not a
// choice: which key does what is the game's.
#pragma once

#include "core/interface/interface.h"

#include "pr/app_event.h"

namespace nexus::app::window_prax {

// The event `input` is; false for one that is none (a resize, the focus). Its text is borrowed from `input`.
bool prax_event(const core::interface::Input& input, PrAppEvent& out);

}  // namespace nexus::app::window_prax
