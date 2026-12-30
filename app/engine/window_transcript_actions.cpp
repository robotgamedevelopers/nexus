#include "app/engine/window_transcript_actions.h"
#include "app/engine/engine.h"

#include "app/engine/attachment_receive.h"
#include "app/engine/window_facts_reader.h"
#include "app/window/composer.h"
#include "app/window/quote_text.h"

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

bool quote_clip(const WindowActionContext& c, const JsonValue& action, std::string& why) {
    const auto* clip = handed_over(c, action, why);
    if (clip == nullptr || !shown(c, why)) return false;
    auto& draft = c.shell.draft_for_session(c.shell.transcript_control().session());
    if (clip->image != nullptr && c.engine != nullptr) {
        c.engine->attach_quoted_image(c.shell.transcript_control().session(), clip->image_path, clip->image_alt, *clip->image);
    } else if (clip->image != nullptr) {
        c.shell.end_prompt_history();
        window::QuotedImageRef image;
        image.path = clip->image_path;
        image.alt = clip->image_alt;
        image.original_bytes.assign(clip->image->begin(), clip->image->end());
        image.header = window::inspect_image_header(image.original_bytes);
        draft.quoted_images.push_back(std::move(image));
    } else {
        const std::string quote = window::quoteForPrompt(clip->text, draft.text);
        if (quote.empty()) return true;   // nothing to quote: the draft and its caret stay
        c.shell.end_prompt_history();
        const std::size_t room = draft.text.size() < window::kPromptBytes ? window::kPromptBytes - draft.text.size() : 0;
        const auto kept = window::cut_to_room(quote, room);
        draft.text += kept;
        if (kept.size() != quote.size()) {
            c.shell.prompt_was_cut(c.shell.transcript_control().session(), quote.size(), kept.size());
        }
    }
    draft.caret = draft.selection_anchor = draft.text.size();
    return true;
}

bool attach_text(const WindowActionContext& c, const JsonValue& action, std::string& why) {
    const auto* clip = handed_over(c, action, why);
    if (clip == nullptr || !shown(c, why)) return false;
    if (clip->text.empty() || clip->text.size() > kMaxAttachmentBytes) {
        why = "a file holds 1 byte to 32 MiB";
        return false;
    }
    const auto session = c.shell.transcript_control().session();
    if (c.engine != nullptr) {
        c.engine->attach_pasted_text(session, clip->text);
        return true;
    }
    window::QuotedImageRef file;
    file.path = window::kPastedName;
    file.original_bytes.assign(clip->text.begin(), clip->text.end());
    c.shell.end_prompt_history();
    c.shell.draft_for_session(session).quoted_images.push_back(std::move(file));
    return true;
}

bool image_not_copied(const WindowActionContext& c, const JsonValue& action, std::string& why) {
    if (!shown(c, why)) return false;
    c.shell.prompt_notes().image_not_copied(c.shell.transcript_control().session(), text(action, "image"));
    return true;
}

}  // namespace nexus::app::engine
