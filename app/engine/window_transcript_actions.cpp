#include "app/engine/window_transcript_actions.h"

#include "app/engine/window_facts_reader.h"
#include "app/window/quote_text.h"
#include "core/window/clipboard_shortcut.h"

#include <algorithm>
#include <cstdint>
#include <variant>
#include <vector>

namespace nexus::app::engine {

namespace {

using starlark::detail::JsonValue;

const JsonValue* field(const JsonValue& action, const char* name) {
    const auto* object = action.as_object();
    if (object == nullptr) return nullptr;
    const auto found = object->find(name);
    return found == object->end() ? nullptr : &found->second;
}

std::string text(const JsonValue& action, const char* name) {
    const auto* value = field(action, name);
    const auto* s = value != nullptr ? value->as_string() : nullptr;
    return s != nullptr ? *s : std::string();
}

bool flag(const JsonValue& action, const char* name) {
    const auto* value = field(action, name);
    const auto* b = value != nullptr ? std::get_if<bool>(&value->data) : nullptr;
    return b != nullptr && *b;
}

std::uint64_t count(const JsonValue& action, const char* name) {
    const auto* value = field(action, name);
    const auto* n = value != nullptr ? std::get_if<std::int64_t>(&value->data) : nullptr;
    return n != nullptr && *n > 0 ? static_cast<std::uint64_t>(*n) : 0;
}

const WindowClip* handed_over(const WindowActionContext& c, const JsonValue& action, std::string& why) {
    const auto* clip = c.clips != nullptr ? c.clips->clip(text(action, "clip")) : nullptr;
    if (clip == nullptr) why = "nothing was handed over under that name";
    return clip;
}

bool shown(const WindowActionContext& c, std::string& why) {
    if (c.shell.transcript_control().session() != 0) return true;
    why = "no conversation is shown";
    return false;
}

// v1.0.80 src/view.h kPromptBytes: what a prompt holds, as much as the server takes.
constexpr std::size_t kPromptBytes = 32 * 1024;

bool write_native(const WindowClip& clip) {
#if defined(__APPLE__)
    return core::window::write_native_clipboard(
        core::window::ClipboardContent{clip.text, clip.html, clip.image, clip.image_type});
#else
    (void)clip;
    return false;
#endif
}

}  // namespace

bool scroll_transcript(const WindowActionContext& c, const JsonValue& action, std::string& why) {
    const std::string what = text(action, "what");
    if (what != "page_up" && what != "page_down" && what != "top" && what != "bottom") {
        why = "it goes page_up, page_down, top or bottom";
        return false;
    }
    if (!shown(c, why)) return false;
    c.shell.transcript_control().ask(what);
    return true;
}

bool find_in_transcript(const WindowActionContext& c, const JsonValue& action, std::string& why) {
    auto& control = c.shell.transcript_control();
    const std::string what = text(action, "what");
    if (what == "open") {
        if (!shown(c, why)) return false;
        control.open_find();
        c.shell.end_prompt_history();
    } else if (what == "close") {
        control.close_find();
    } else if (what == "next" || what == "previous") {
        if (control.find_open) control.ask("find_" + what);
    } else if (what == "query") {
        control.set_query(text(action, "text"));
    } else if (what == "count") {
        // A count of a session no longer shown says nothing of the one that is.
        if (text(action, "session") != std::to_string(control.session())) return true;
        control.count(count(action, "current"), count(action, "total"), flag(action, "capped"));
    } else {
        why = "it is open, close, next, previous, query or count";
        return false;
    }
    return true;
}

bool copy_selection(const WindowActionContext& c, const JsonValue&, std::string& why) {
    if (!shown(c, why)) return false;
    c.shell.transcript_control().ask("copy_selection");
    return true;
}

bool copy_message(const WindowActionContext& c, const JsonValue&, std::string& why) {
    if (!shown(c, why)) return false;
    c.shell.transcript_control().ask("copy_message");
    return true;
}

bool transcript_selected(const WindowActionContext& c, const JsonValue& action, std::string&) {
    c.shell.transcript_control().selected = flag(action, "selected");
    return true;
}

bool copy_clip(const WindowActionContext& c, const JsonValue& action, std::string& why) {
    const auto* clip = handed_over(c, action, why);
    if (clip == nullptr) return false;
    if (c.write_clip ? c.write_clip(*clip) : write_native(*clip)) return true;
    why = "the system refused the clipboard";
    return false;
}

bool quote_clip(const WindowActionContext& c, const JsonValue& action, std::string& why) {
    const auto* clip = handed_over(c, action, why);
    if (clip == nullptr || !shown(c, why)) return false;
    auto& draft = c.shell.draft_for_session(c.shell.transcript_control().session());
    c.shell.end_prompt_history();
    if (clip->image != nullptr) {
        window::QuotedImageRef image;
        image.path = clip->image_path;
        image.alt = clip->image_alt;
        image.original_bytes.assign(clip->image->begin(), clip->image->end());
        image.header = window::inspect_image_header(image.original_bytes);
        draft.quoted_images.push_back(std::move(image));
    } else {
        std::string quote = window::quoteForPrompt(clip->text, draft.text);
        const std::size_t room = draft.text.size() < kPromptBytes ? kPromptBytes - draft.text.size() : 0;
        if (quote.size() > room) {
            std::size_t n = room;   // cut before a character's first byte
            while (n > 0 && (static_cast<unsigned char>(quote[n]) & 0xC0) == 0x80) --n;
            quote.resize(n);
        }
        draft.text += quote;
    }
    draft.caret = draft.selection_anchor = draft.text.size();
    return true;
}

}  // namespace nexus::app::engine
