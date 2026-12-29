// The actions of the transcript's moving part (piece W2), lines of app/engine/window_actions.cpp's table. Each returns
// false with `why` when it was not carried out.
#pragma once

#include "app/engine/window_actions.h"
#include "app/starlark/json_lite.h"

#include <string>

namespace nexus::app::engine {

// {"do": "scroll_transcript", "what": "page_up" | "page_down" | "top" | "bottom"}
bool scroll_transcript(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "find", "what": "open" | "close" | "next" | "previous"}, {"what": "query", "text"},
// {"what": "count", "session", "current", "total", "capped"}: what the element counted.
bool find_in_transcript(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "copy_selection"}, {"do": "copy_message"}: the element copies, and says "copied" when the system took it.
bool copy_selection(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
bool copy_message(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "transcript_selected", "selected"}
bool transcript_selected(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "quote", "clip"}: at the end of the shown session's draft, as a quote, the caret on the line under it; an
// image's clip is attached to the draft instead, as the file it is. Nothing is sent.
bool quote_clip(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "attach_text", "clip"}: a long paste goes with the next message as a file of its own, pasted.txt.
bool attach_text(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "image_not_copied", "image": its path}: the conversation says so under its entries.
bool image_not_copied(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);

}  // namespace nexus::app::engine
