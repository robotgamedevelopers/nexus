// A draft that carries quotes, sent as v1.0.80 sent a prompt with attachments (src/frame_host.cpp deliver,
// completeUpload). A quoted reply image is an attachment of its original bytes (v1 quoteImageIntoPrompt stages it
// as a pasted image is); a quoted text is a Markdown quote ahead of the typed text (v1 quoteForPrompt). Each
// attachment is named in the prompt by a line of its own, `[<name> (<n> bytes) #<k>]`, ahead of the text; each is
// uploaded to the server in turn (WindowSync::send_upload, placed by the server in the session's incoming/), and
// its line becomes the path the server gives. When every one has landed the prompt is sent. While that runs the
// draft stays as it is; a failed upload leaves it so and says why, and nothing is sent.
//
// Every word the person reads here is the window's Starlark's (scripts/views/attachments.star).
#include "app/engine/engine.h"
#include "app/starlark/json_lite.h"

#include <algorithm>
#include <cstdio>

namespace nexus::app::engine {
namespace {

namespace jl = nexus::starlark::detail;

// v1 imageFileName (src/image_clip.cpp): the path's last part when it is a name a file may have, else by kind.
std::string image_file_name(const window::QuotedImageRef& image, const std::vector<std::uint8_t>& bytes) {
    const auto slash = image.path.find_last_of('/');
    std::string name = slash == std::string::npos ? image.path : image.path.substr(slash + 1);
    bool fine = !name.empty() && name != "." && name != ".." && name.size() <= 255;
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 32 || c == 127 || c == '\\') fine = false;
    }
    if (fine) return name;
    window::ImageFormat kind = window::inspect_image_header(bytes).format;
    if (kind == window::ImageFormat::Unknown) kind = image.header.format;
    switch (kind) {
    case window::ImageFormat::Png: return "image.png";
    case window::ImageFormat::Jpeg: return "image.jpg";
    case window::ImageFormat::Gif: return "image.gif";
    case window::ImageFormat::Webp: return "image.webp";
    case window::ImageFormat::Unknown: break;
    }
    return "image";
}

// v1 quoteForPrompt (src/chat_selection.cpp): `> ` lines, then a blank line, after a blank line from `before`.
std::string quote_for_prompt(std::string_view selected, std::string_view before) {
    while (!selected.empty() && (selected.back() == '\n' || selected.back() == '\r' || selected.back() == ' ' ||
                                 selected.back() == '\t')) {
        selected.remove_suffix(1);
    }
    while (!selected.empty() && (selected.front() == '\n' || selected.front() == '\r')) selected.remove_prefix(1);
    if (selected.empty()) return {};
    const bool ends_blank = before.size() >= 2 && before.substr(before.size() - 2) == "\n\n";
    std::string out = before.empty() || ends_blank ? "" : before.back() == '\n' ? "\n" : "\n\n";
    for (;;) {
        const auto end = selected.find('\n');
        auto line = selected.substr(0, end);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        out += line.empty() ? ">" : "> ";
        out += line;
        out += '\n';
        if (end == std::string_view::npos) break;
        selected.remove_prefix(end + 1);
    }
    return out + "\n";
}

}  // namespace

std::string goal_set_text(const std::string& text) {
    static constexpr std::string_view kGoal = "/goal ";
    if (text.compare(0, kGoal.size(), kGoal) != 0) return {};
    const auto start = text.find_first_not_of(" \t", kGoal.size());
    return start == std::string::npos ? std::string() : text.substr(start);
}

void UnifiedWindowEngine::TakenDraft::leave(window::DraftState& draft) const {
    for (const auto& image : images) {
        const auto at =
            std::find_if(draft.quoted_images.begin(), draft.quoted_images.end(),
                         [&image](const auto& q) { return q.path == image.first && q.blob_id == image.second; });
        if (at != draft.quoted_images.end()) draft.quoted_images.erase(at);
    }
    for (const auto& block : text_blocks) {
        const auto at = std::find(draft.quoted_text_blocks.begin(), draft.quoted_text_blocks.end(), block);
        if (at != draft.quoted_text_blocks.end()) draft.quoted_text_blocks.erase(at);
    }
    if (draft.text != typed) return;
    draft.text.clear();
    draft.caret = 0;
    draft.selection_anchor = 0;
}

std::string UnifiedWindowEngine::attachment_words(const char* fn, const std::string& args_json) const {
    const auto said = call_view("scripts/views/attachments.star", fn, args_json);
    starlark::detail::JsonValue value;
    std::string why;
    if (said.ok && starlark::detail::parse_json(said.result_json, value, why)) {
        if (const auto* text = value.as_string()) return *text;
    }
    std::fprintf(stderr, "nexus window: missing attachment words %s\n", fn);
    return {};
}

bool UnifiedWindowEngine::draft_upload_pending(std::uint64_t session_id) const {
    return draft_uploads_.count(session_id) != 0;
}

bool UnifiedWindowEngine::begin_draft_send_with_quotes(std::uint64_t sid) {
    if (draft_uploads_.count(sid) != 0) {
        shell_.append_session_command_notice(sid, attachment_words("attachment_uploading_text", "[]"));
        return false;
    }
    const auto& draft = shell_.draft_for_session(sid);
    const std::string typed = draft.text;
    TakenDraft taken{typed, {}, draft.quoted_text_blocks};
    for (const auto& image : draft.quoted_images) taken.images.emplace_back(image.path, image.blob_id);

    std::vector<DraftUploadFile> files;
    std::string markers;
    for (const auto& image : draft.quoted_images) {
        std::vector<std::uint8_t> bytes = image.original_bytes;
        if (bytes.empty() && win_sync_ && !image.blob_id.empty()) {
            if (auto held = win_sync_->get_blob(image.blob_id)) bytes.assign(held->begin(), held->end());
        }
        const std::string name = image_file_name(image, bytes);
        if (bytes.empty()) {
            shell_.append_session_command_notice(
                sid, attachment_words("attachment_not_loaded_text", "[" + jl::json_escape(name) + "]"));
            return false;
        }
        DraftUploadFile file;
        file.name = name;
        file.marker = "[" + name + " (" + std::to_string(bytes.size()) + " bytes) #" +
                      std::to_string(++next_attachment_number_) + "]";
        file.bytes = std::move(bytes);
        markers += file.marker + "\n";
        files.push_back(std::move(file));
    }

    std::string quotes;
    for (const auto& block : draft.quoted_text_blocks) quotes += quote_for_prompt(block, quotes);
    const std::string body = quotes + typed;
    if (files.empty() && body.find_first_not_of(" \t\n\r\f\v") == std::string::npos) return false;

    std::string text = body.empty() && !markers.empty() ? markers.substr(0, markers.size() - 1) : markers + body;
    const std::string goal = goal_set_text(body);
    if (!files.empty() && !goal.empty()) text = "/goal " + markers + goal;
    if (files.empty()) {
        send_composed_draft(sid, std::move(taken), text);
        return true;
    }
    if (!win_sync_) return false;

    DraftUpload upload;
    upload.taken = std::move(taken);
    upload.text = std::move(text);
    upload.files = std::move(files);
    const auto& first = upload.files.front();
    if (!win_sync_->send_upload(std::to_string(sid), first.name, first.bytes, &upload.upload_id).is_ok()) {
        shell_.append_session_command_notice(
            sid, attachment_words("attachment_upload_failed_text",
                                  "[" + jl::json_escape(first.name) + "," + jl::json_escape("malformed-upload") + "]"));
        return false;
    }
    draft_uploads_.emplace(sid, std::move(upload));
    shell_.press_prompt(sid, window::PressedPrompts::kUnsent);     // at work from the press, not from the files' arrival
    return true;
}

void UnifiedWindowEngine::advance_draft_uploads() {
    if (!win_sync_) return;
    for (auto it = draft_uploads_.begin(); it != draft_uploads_.end();) {
        const auto sid = it->first;
        DraftUpload& up = it->second;
        auto answer = win_sync_->take_upload_answer(up.upload_id);
        if (!answer) {
            ++it;
            continue;
        }
        const DraftUploadFile& file = up.files[up.next];
        auto& pressed = shell_.pressed_for_session(sid);
        if (!answer->placed) {
            pressed.drop(window::PressedPrompts::kUnsent);
            shell_.append_session_command_notice(
                sid, attachment_words("attachment_upload_failed_text",
                                      "[" + jl::json_escape(file.name) + "," + jl::json_escape(answer->text) + "]"));
            it = draft_uploads_.erase(it);
            continue;
        }
        // Only the prompt's own lines are replaced; the path keeps the file's name.
        for (std::size_t pos = 0; (pos = up.text.find(file.marker, pos)) != std::string::npos;) {
            up.text.replace(pos, file.marker.size(), answer->text);
            pos += answer->text.size();
        }
        if (++up.next < up.files.size()) {
            const auto& next = up.files[up.next];
            if (!win_sync_->send_upload(std::to_string(sid), next.name, next.bytes, &up.upload_id).is_ok()) {
                pressed.drop(window::PressedPrompts::kUnsent);
                shell_.append_session_command_notice(
                    sid, attachment_words("attachment_upload_failed_text",
                                          "[" + jl::json_escape(next.name) + "," +
                                              jl::json_escape("malformed-upload") + "]"));
                it = draft_uploads_.erase(it);
                continue;
            }
            ++it;
            continue;
        }
        TakenDraft taken = std::move(up.taken);
        const std::string text = std::move(up.text);
        it = draft_uploads_.erase(it);
        if (text.size() > sync::kMaxPromptBytes) {
            pressed.drop(window::PressedPrompts::kUnsent);
            shell_.append_session_command_notice(sid, attachment_words("attachment_paths_too_long_text", "[]"));
            continue;
        }
        send_composed_draft(sid, std::move(taken), text);
    }
}

void UnifiedWindowEngine::send_composed_draft(std::uint64_t sid, TakenDraft taken, const std::string& text) {
    std::uint64_t seq = 0;
    const auto result = submit_session_prompt(std::to_string(sid), text, &seq);
    if (!result.is_ok()) {
        shell_.pressed_for_session(sid).drop(window::PressedPrompts::kUnsent);
        shell_.append_session_command_notice(
            sid, attachment_words("attachment_prompt_failed_text", "[" + jl::json_escape(result.message) + "]"));
        return;
    }
    if (!shell_.pressed_for_session(sid).sent(seq)) shell_.press_prompt(sid, seq);
    shell_.own_prompt_sent(sid);
    draft_submissions_.emplace(sid, DraftSubmission{seq, text, std::nullopt, std::move(taken)});
    checkpoint_composers();
}

}  // namespace nexus::app::engine
