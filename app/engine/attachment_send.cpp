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

std::string goal_set_text(const std::string& text) {
    static constexpr std::string_view kGoal = "/goal ";
    if (text.compare(0, kGoal.size(), kGoal) != 0) return {};
    const auto start = text.find_first_not_of(" \t", kGoal.size());
    return start == std::string::npos ? std::string() : text.substr(start);
}

std::string UnifiedWindowEngine::attachment_words(const char* fn, const std::string& args_json) const {
    return view_words("scripts/views/attachments.star", fn, args_json);
}

std::string UnifiedWindowEngine::view_words(const char* module, const char* fn, const std::string& args_json) const {
    const auto said = call_view(module, fn, args_json);
    starlark::detail::JsonValue value;
    std::string why;
    if (said.ok && starlark::detail::parse_json(said.result_json, value, why)) {
        if (const auto* text = value.as_string()) return *text;
    }
    std::fprintf(stderr, "nexus window: missing words %s\n", fn);
    return {};
}

// The bytes of a quoted image, empty while the window does not hold them.
std::vector<std::uint8_t> UnifiedWindowEngine::image_bytes(const window::QuotedImageRef& image) const {
    if (image.file_bytes) return *image.file_bytes;
    if (!image.original_bytes.empty() || image.blob_id.empty() || !win_sync_) return image.original_bytes;
    const auto held = win_sync_->get_blob(image.blob_id);
    return held ? std::vector<std::uint8_t>(held->begin(), held->end()) : std::vector<std::uint8_t>{};
}

// The name of the first of the draft's images that cannot go yet, or empty.
std::string UnifiedWindowEngine::image_not_loaded(const window::DraftState& draft) const {
    for (const auto& image : draft.quoted_images) {
        // A failed or still-loading chip stays on the draft. It is not "has not loaded yet".
        if (image.file_state == window::QuotedFileState::Failed ||
            image.file_state == window::QuotedFileState::Loading)
            continue;
        // An empty file is ready. A picture whose bytes are still a blob is not.
        if (image.file_bytes) {
            if (image.file_bytes->empty() && !image.blob_id.empty())
                return image_file_name(image, *image.file_bytes);
            continue;
        }
        const auto bytes = image_bytes(image);
        if (bytes.empty() && !image.blob_id.empty()) return image_file_name(image, bytes);
    }
    return {};
}

bool UnifiedWindowEngine::draft_upload_pending(std::uint64_t session_id) const {
    return draft_uploads_.count(session_id) != 0;
}

// Takes the message out of the prompt and starts its first file. `interrupt`: the AI is woken to read it once it is sent.
bool UnifiedWindowEngine::begin_draft_send_with_images(std::uint64_t sid, bool interrupt) {
    // One message's files at a time, whichever conversation it is in, as v1 (src/frame_host.cpp upload_.valid()).
    if (!draft_uploads_.empty()) {
        shell_.problem_lines().say(sid, attachment_words("attachment_uploading_text", "[]"));
        return false;
    }
    auto upload = take_draft_with_images(sid);
    if (!upload) return false;
    upload->take_after = interrupt;
    return start_upload(sid, std::move(*upload));
}

// The message with images, out of the prompt, its files read. Nothing, and why said, for one that is not loaded.
// Ready images go with it. Loading and failed stay, in order (v1 PromptAttachments::take).
std::optional<UnifiedWindowEngine::DraftUpload> UnifiedWindowEngine::take_draft_with_images(std::uint64_t sid) {
    if (!win_sync_) return std::nullopt;
    auto& draft = shell_.draft_for_session(sid);

    for (const auto& image : draft.quoted_images) {
        if (image.file_state == window::QuotedFileState::Failed ||
            image.file_state == window::QuotedFileState::Loading)
            continue;
        if (image.file_bytes) {
            if (!image.file_bytes->empty()) continue;
            const std::string name = image_file_name(image, *image.file_bytes);
            shell_.problem_lines().say(
                sid, attachment_words("attachment_not_loaded_text", "[" + jl::json_escape(name) + "]"));
            return std::nullopt;
        }
        const auto bytes = image_bytes(image);
        if (bytes.empty()) {
            const std::string name = image_file_name(image, bytes);
            shell_.problem_lines().say(
                sid, attachment_words("attachment_not_loaded_text", "[" + jl::json_escape(name) + "]"));
            return std::nullopt;
        }
    }

    std::vector<window::QuotedImageRef> staying;
    std::vector<window::QuotedImageRef> going;
    std::size_t seen = 0;
    auto consider = [&](window::QuotedImageRef& image) {
        const bool ready = image.file_state != window::QuotedFileState::Failed &&
                           image.file_state != window::QuotedFileState::Loading &&
                           (image.blob_id.empty() ||
                            !(image.file_bytes ? image.file_bytes->empty() : image_bytes(image).empty()));
        if (ready) going.push_back(std::move(image));
        else staying.push_back(std::move(image));
        return ready;
    };
    for (auto& message : draft.returned) {
        std::uint64_t kept = 0;
        const auto owned = message.images;
        for (std::uint64_t n = 0; n < owned && seen < draft.quoted_images.size(); ++n, ++seen) {
            if (!consider(draft.quoted_images[seen])) ++kept;
        }
        message.images = kept;
    }
    for (; seen < draft.quoted_images.size(); ++seen) (void)consider(draft.quoted_images[seen]);
    draft.quoted_images = std::move(staying);

    DraftUpload upload;
    if (going.empty()) {
        // A goal with only a loading or a failed chip stays a goal. What is held waits.
        const std::string goal = goal_set_text(draft.text);
        if (!goal.empty()) {
            upload.typed = draft.text;
            upload.text = upload.shown = upload.typed;
            upload.order = pressed_now();
            window::composer::clear_text(draft);
            return upload;
        }
        if (window::composer::blank(window::composer::body(draft)) && draft.held_text.empty()) return std::nullopt;
        upload.typed = window::composer::take(draft);
        upload.text = upload.typed;
        upload.shown = upload.text;
        upload.order = pressed_now();
        return upload;
    }

    std::string markers;
    for (const auto& image : going) {
        DraftUploadFile file;
        if (image.file_bytes) file.held = image.file_bytes;
        else file.bytes = image_bytes(image);
        const auto& raw = file.payload();
        const std::string name = image_file_name(image, raw);
        file.name = name;
        file.marker = "[" + (name == window::kPastedName ? std::string("Pasted") : name) + " (" + std::to_string(raw.size()) + " bytes) #" +
                      std::to_string(++next_attachment_number_) + "]";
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
    upload.images = std::move(going);
    upload.order = pressed_now();
    return upload;
}
bool UnifiedWindowEngine::start_upload(std::uint64_t sid, DraftUpload upload) {
    upload.order = pressed_now();   // one that waited for another message comes after it
    if (upload.files.empty()) {
        if (window::composer::blank(upload.text)) return false;
        const bool interrupt = upload.take_after;
        const bool sent = send_prompt(sid, std::move(upload.text), std::nullopt);
        if (sent && interrupt) take_queue();
        return sent;
    }
    const auto& first = upload.files.front();
    if (!win_sync_->send_upload(std::to_string(sid), first.name, first.payload(), &upload.upload_id).is_ok()) {
        const std::string name = first.name;
        take_back_upload(sid, std::move(upload));
        shell_.problem_lines().say(
            sid, attachment_words("attachment_upload_failed_text",
                                  "[" + jl::json_escape(name) + "," + jl::json_escape("malformed-upload") + "]"));
        return false;
    }
    // Its bubble shows each image from its first frame, by its marker, so the message does not change shape when the
    // server's own entry takes its place (v1 keepSentPicture).
    for (auto& file : upload.files) {
        const auto& raw = file.payload();
        const auto extent = window::inspect_image_header(raw);
        file.shown = std::make_shared<const std::string>(raw.begin(), raw.end());
        file.width_px = extent.width_px;
        file.height_px = extent.height_px;
        shell_.sent_pictures().keep(sid, file.marker, file.shown, file.width_px, file.height_px, true);
    }
    draft_uploads_.emplace(sid, std::move(upload));
    shell_.press_prompt(sid, window::PressedPrompts::kUnsent);     // at work from the press, not from the files' arrival
    return true;
}

// A message whose files did not all land: the person's again, before what he held or quoted since.
void UnifiedWindowEngine::take_back_upload(std::uint64_t sid, DraftUpload upload) {
    shell_.pressed_for_session(sid).drop(window::PressedPrompts::kUnsent);
    auto& draft = shell_.draft_for_session(sid);
    window::composer::hold_again(draft, upload.order, std::move(upload.typed), std::move(upload.images));
}

// What waited for an upload and was not sent is in the prompt again, when nothing was typed since; a goal, whose words
// are the person's to the AI, is held if something was.
void UnifiedWindowEngine::take_back_waiting(window::DraftState& draft, AfterUpload next) const {
    const auto order = next.upload ? next.upload->order : pressed_now();
    if (next.upload) window::composer::hold_again(draft, order, {}, std::move(next.upload->images));
    if (!draft.text.empty() && !goal_set_text(next.text).empty()) window::composer::hold_again(draft, order, std::move(next.text));
    else window::composer::type_again(draft, std::move(next.text));
}

// The place of a message pressed now that no command carries yet.
std::uint64_t UnifiedWindowEngine::pressed_now() const {
    return window::composer::pressed_after(win_sync_ ? win_sync_->command_checkpoint_range().last_sequence : 0);
}

// The commands that waited for files, once none are on their way, whether or not they landed (v1 pollUpload), in the
// order they were pressed, whichever sessions they are for. A goal with files of its own is the next upload, and the rest
// wait for that.
void UnifiedWindowEngine::send_after_uploads() {
    while (draft_uploads_.empty() && !after_uploads_.empty()) {
        const auto first = std::min_element(after_uploads_.begin(), after_uploads_.end(), [](const auto& a, const auto& b) {
            return a.second.front().pressed < b.second.front().pressed;
        });
        const auto sid = first->first;
        auto next = std::move(first->second.front());
        first->second.pop_front();
        if (first->second.empty()) after_uploads_.erase(first);   // none is kept empty
        if (next.upload) {
            (void)start_upload(sid, std::move(*next.upload));
        } else {
            entering_for_him_ = next.entered_for_him;
            if (!send_prompt(sid, next.text, next.position))
                window::composer::type_again(shell_.draft_for_session(sid), std::move(next.text));
            entering_for_him_ = false;
        }
        checkpoint_composers();
    }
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
            shell_.problem_lines().say(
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
        shell_.sent_pictures().keep(sid, answer->text, file.shown, file.width_px, file.height_px);
        if (++up.next < up.files.size()) {
            const auto& next = up.files[up.next];
            if (!win_sync_->send_upload(std::to_string(sid), next.name, next.payload(), &up.upload_id).is_ok()) {
                shell_.problem_lines().say(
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
            shell_.problem_lines().say(sid, attachment_words("attachment_paths_too_long_text", "[]"));
            take_back_upload(sid, std::move(up));
            it = draft_uploads_.erase(it);
            continue;
        }
        const bool take_after = up.take_after;
        std::uint64_t seq = 0;
        const auto result = submit_session_prompt(std::to_string(sid), up.text, &seq);
        if (!result.is_ok()) {
            shell_.problem_lines().say(
                sid, attachment_words("attachment_prompt_failed_text", "[" + jl::json_escape(result.message) + "]"));
            take_back_upload(sid, std::move(up));
            it = draft_uploads_.erase(it);
            continue;
        }
        if (!shell_.pressed_for_session(sid).sent(seq)) shell_.press_prompt(sid, seq);
        shell_.own_prompt_sent(sid);
        shell_.sent_pictures().label(sid, up.text, up.shown);
        window::SentPrompt sent{seq, sid, std::move(up.shown)};
        sent.typed = std::move(up.typed);
        sent.placed = std::move(up.text);
        sent.images = std::move(up.images);
        sent_prompts_.sent(std::move(sent));
        it = draft_uploads_.erase(it);
        // The session it went to, whichever shows now.
        if (take_after) (void)send_session_action(sync::kCmdSessionTakeQueue, sid);
        checkpoint_composers();
    }
    send_after_uploads();
}

}  // namespace nexus::app::engine
