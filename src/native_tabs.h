// Native Prax tab implementations register a renderer by name. The Starlark window chooses where it appears.
#pragma once

#include "model.h"
#include "pr/kit.h"

#include <map>

namespace nexus {
// Draws a native tab's body; returns its text field, if it has one, or kPrLayoutNodeNone (View::textFields).
using NativeTabDraw = PrLayoutNode (*)(PrKit*, PrLayoutNode, Model&, bool canFocus);
using NativeTabs = std::map<std::string, NativeTabDraw>;
PrLayoutNode drawTabTextArea(PrKit* kit, PrLayoutNode parent, Model& model, bool canFocus);
}
