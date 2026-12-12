// The person's own customization layer (docs/ui-configuration.md, "Changing the UI by talking to an AI"): settings over
// the shipped client config, kept in the client's home (ui-layer.json) with a log of every change
// (ui-layer-history.jsonl: when, who asked, which AI, what from what). The window's policy reader merges it into the
// config it compiles, so a change is live at the next frame; the shipped defaults are never written. The pure part
// (planning, the locked list, show, history) is policy/native/src/ui_layer.rs.
#pragma once

#include <string>

namespace nexus {

// One call on the layer in the client home `dir`. `request` is JSON:
//   {"verb":"show","key":"transcript_style.scanner_motion"}  (key optional: every setting)
//   {"verb":"history"} or {"verb":"check","config":C} or {"verb":"apply","config":C,"who":W,"ai":A,"time":T}
//   {"verb":"set","key":K,"value":V,"who":W,"ai":A,"time":T}, {"verb":"unset","key":K,...}, {"verb":"undo",...}
// A change is checked by the window's own validator (windowPolicyProblem, over the bundle in `dir` with the changed
// layer) and written only when the window takes it; a refused one writes nothing and says why. A locked setting
// (AGENTS.md) is readable and never changed. The answer is JSON: {"ok":true,...} or {"ok":false,"why":"..."}.
std::string uiLayerCall(const std::string& dir, const std::string& request);

} // namespace nexus
