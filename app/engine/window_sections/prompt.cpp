#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"
#include "app/sync/prompt_outbox.h"

namespace nexus::app::engine::window_sections {

// Whether the shown session's draft is empty and whether the prompt has the keyboard. The draft is not here: a keystroke
// must not call the game. What stands above it changes on a press alone: `held`, the held text, `sending`, what is on its
// way, and `queued`, what waits unread on the server. `images` is how many go with the next message.
std::string prompt(const WindowStateInput& in) {
    const auto* tab = in.shell.tab_strip().active_tab();
    const auto& drafts = in.shell.composer_drafts();
    const auto draft = drafts.find(tab != nullptr ? tab->session_id : 0);
    const bool empty = draft == drafts.end() || (draft->second.text.empty() && draft->second.quoted_images.empty() &&
                                                 draft->second.quoted_text_blocks.empty());
    const auto list = [](const std::vector<std::string>& texts) {
        std::string out = "[";
        for (const auto& text : texts) out += (out.size() > 1 ? "," : "") + starlark::detail::json_escape(text);
        return out + "]";
    };
    std::vector<std::string> queued;
    if (in.sync != nullptr && tab != nullptr) {
        if (const auto held = in.sync->get(sync::kKindSessionPromptQueue, std::to_string(tab->session_id)))
            (void)sync::decode_session_prompt_queue(held->value, queued);
    }
    std::vector<std::string> failures;
    if (draft != drafts.end()) {
        for (const auto& image : draft->second.quoted_images) {
            if (image.file_state != window::QuotedFileState::Failed) continue;
            failures.push_back(image.file_error.empty() ? std::string("The file could not be read.") : image.file_error);
        }
    }
    return std::string("{\"empty\":") + (empty ? "true" : "false") + ",\"held\":" +
           starlark::detail::json_escape(draft != drafts.end() ? draft->second.held_text : std::string()) +
           ",\"sending\":" + list(in.sending) + ",\"queued\":" + list(queued) + ",\"images\":" +
           std::to_string(draft != drafts.end() ? draft->second.quoted_images.size() : std::size_t{0}) + ",\"failures\":" + list(failures) + ",\"focused\":" +
           (in.shell.focused_composer_session() != 0 ? "true" : "false") + "}";
}

}  // namespace nexus::app::engine::window_sections
