// The server terminals' emulator as the server reaches it: Prax's lib/vterm in a module of its own (vterm_screen.cpp),
// whose bytes are inside the application module (embedded_module.cpp), so that an install carries it with no file more
// and the signature over the application module covers it. The application module itself holds no Prax and needs none
// of its libraries (app_application_holds_no_prax); the module is loaded at the first terminal, on the terminals'
// thread, and never before. A build without Prax (GCC) has no such module, and a terminal there says so.
#pragma once

#include "../terminal_screen.h"

namespace nexus::app::terminals {

[[nodiscard]] ScreenFactory vterm_screens();

}  // namespace nexus::app::terminals
