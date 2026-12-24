// A draft that carries quotes, sent as v1.0.80 sent a prompt with attachments (src/frame_host.cpp deliver,
// completeUpload). A quoted reply image is an attachment of its original bytes (v1 quoteImageIntoPrompt stages it
// as a pasted image is); a quoted text is a Markdown quote ahead of the typed text (v1 quoteForPrompt). Each
// attachment is named in the prompt by a line of its own, `[<name> (<n> bytes) #<k>]`, ahead of the text; each is
// uploaded to the server in turn (WindowSync::send_upload, placed by the server in the session's incoming/), and
// its line becomes the path the server gives. When every one has landed the prompt is sent. The message leaves the
// prompt on the press; one that cannot go comes back, its text held and its images waiting, and the window says why.
//
// Every word the person reads here is the window's Starlark's (scripts/views/attachments.star).
#include "app/engine/engine.h"
#include "app/starlark/json_lite.h"
#include "app/sync/session_action.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <utility>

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

}  // namespace

// v1 View::goalSetText: the goal of a `/goal <text>` line, else empty.
std::string goal_set_text(const std::string& text) {
    static constexpr std::string_view kGoal = "/goal ";
    if (text.compare(0, kGoal.size(), kGoal) != 0) return {};
    const auto start = text.find_first_not_of(" \t", kGoal.size());
    return start == std::string::npos ? std::string() : text.substr(start);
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

// Takes the message out of the prompt and starts its first file. `interrupt`: the AI is woken to read it once it is sent.
bool UnifiedWindowEngine::begin_draft_send_with_images(std::uint64_t sid, bool interrupt) {
    if (draft_uploads_.count(sid) != 0) {
        shell_.append_session_command_notice(sid, attachment_words("attachment_uploading_text", "[]"));
        return false;
    }
    if (!win_sync_) return false;
    auto& draft = shell_.draft_for_session(sid);

    DraftUpload upload;
    std::string markers;
    for (const auto& image : draft.quoted_images) {
        std::vector<std::uint8_t> bytes = image.original_bytes;
        if (bytes.empty() && !image.blob_id.empty()) {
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
        upload.files.push_back(std::move(file));
    }

    // A goal set with files goes alone, as any command; what is held waits.
    const std::string goal = goal_set_text(draft.text);
    if (goal.empty()) {
        upload.typed = window::composer::take(draft);
    } else {
        upload.typed = draft.text;
        window::composer::clear_text(draft);
    }
    upload.text = upload.typed.empty() ? markers.substr(0, markers.size() - 1) : markers + upload.typed;
    if (!goal.empty()) upload.text = "/goal " + markers + goal;
    upload.shown = upload.text;
    upload.take_after = interrupt;
    upload.images = std::exchange(draft.quoted_images, {});
    const auto& first = upload.files.front();
    if (!win_sync_->send_upload(std::to_string(sid), first.name, first.bytes, &upload.upload_id).is_ok()) {
        const std::string name = first.name;
        take_back_upload(sid, std::move(upload));
        shell_.append_session_command_notice(
            sid, attachment_words("attachment_upload_failed_text",
                                  "[" + jl::json_escape(name) + "," + jl::json_escape("malformed-upload") + "]"));
        return false;
    }
    draft_uploads_.emplace(sid, std::move(upload));
    return true;
}

// A message whose files did not all land: the person's again, before what he held or quoted since.
void UnifiedWindowEngine::take_back_upload(std::uint64_t sid, DraftUpload upload) {
    auto& draft = shell_.draft_for_session(sid);
    window::composer::hold_again(draft, std::move(upload.typed));
    draft.quoted_images.insert(draft.quoted_images.begin(), std::make_move_iterator(upload.images.begin()),
                               std::make_move_iterator(upload.images.end()));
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
        if (!answer->placed) {
            shell_.append_session_command_notice(
                sid, attachment_words("attachment_upload_failed_text",
                                      "[" + jl::json_escape(file.name) + "," + jl::json_escape(answer->text) + "]"));
            take_back_upload(sid, std::move(up));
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
                shell_.append_session_command_notice(
                    sid, attachment_words("attachment_upload_failed_text",
                                          "[" + jl::json_escape(next.name) + "," +
                                              jl::json_escape("malformed-upload") + "]"));
                take_back_upload(sid, std::move(up));
                it = draft_uploads_.erase(it);
                continue;
            }
            ++it;
            continue;
        }
        if (up.text.size() > sync::kMaxPromptBytes) {
            shell_.append_session_command_notice(sid, attachment_words("attachment_paths_too_long_text", "[]"));
            take_back_upload(sid, std::move(up));
            it = draft_uploads_.erase(it);
            continue;
        }
        const bool take_after = up.take_after;
        std::uint64_t seq = 0;
        const auto result = submit_session_prompt(std::to_string(sid), up.text, &seq);
        if (!result.is_ok()) {
            shell_.append_session_command_notice(
                sid, attachment_words("attachment_prompt_failed_text", "[" + jl::json_escape(result.message) + "]"));
            take_back_upload(sid, std::move(up));
            it = draft_uploads_.erase(it);
            continue;
        }
        shell_.press_prompt(sid, seq);
        sent_prompts_.sent({seq, sid, std::move(up.shown), std::nullopt, false});
        it = draft_uploads_.erase(it);
        // The session it went to, whichever shows now.
        if (take_after) (void)send_session_action(sync::kCmdSessionTakeQueue, sid);
        checkpoint_composers();
    }
}

}  // namespace nexus::app::engine
