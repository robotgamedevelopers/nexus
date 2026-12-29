// {"kind": "terminal"}: one of the server's terminals, in Prax's terminal view (pr/terminal.h), as v1.0.80's desktop
// window draws its own (src/terminals.cpp show): its scrollback, selection, mouse reports, composition and the
// question before a paste of several lines are that view's. A web link does not open: the view does that only through an
// application of Prax's, which the window has not. The program behind the view is the server's shell: what the view writes to it goes to the
// server (WindowEdits::terminal_input), its size too (terminal_resize), and what it reads is the server's screen, painted
// (WindowFacts::terminal, app/terminals/terminal_view.h paint_terminal).
//
//   key           needed
//   tab           the id of the tab it is for (a string, as in the state)
//   shown         false: it draws nothing and keeps its place, its selection and its scrollback, as a hidden tab's does
//   focus         true: it takes the keyboard whenever it is shown without it
//   size, family  the font, in logical px; the family falls back to the system's monospaced one
//   background    the screen's own background
//   and its place (elements/place.h)
//
// It says {"kind": "terminal_ended", "key", "tab", "ended"} once when its shell has ended, shown or not.
#pragma once

#include "element.h"

namespace nexus::app::window_prax {

std::unique_ptr<Element> make_terminal();

}  // namespace nexus::app::window_prax
