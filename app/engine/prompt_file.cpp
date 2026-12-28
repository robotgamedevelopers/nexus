// A paste or a drop onto the focused prompt. prompt_file_step chooses; this reads and attaches.
#include "app/engine/engine.h"
#include "app/engine/prompt_file.h"
#include "app/engine/attachment_receive.h"

#include <chrono>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::engine {
namespace {

std::string last_component(std::string_view path) {
    while (!path.empty() && (path.back() == '/' || path.back() == '\\')) path.remove_suffix(1);
    const auto cut = path.find_last_of("/\\");
    if (cut != std::string_view::npos) path.remove_prefix(cut + 1);
    return std::string(path);
}

bool unnamed(const std::string& name) { return name.empty() || name == "." || name == ".."; }

}  // namespace

void UnifiedWindowEngine::take_clipboard(const core::interface::Input& input, core::platform::Handle image) {
    // v1.0.80 src/frame_host.cpp route: while locked, nothing is pasted or dropped. The handle is closed unread.
    if (!shell_.client_lock().draws_content()) return;

    using core::interface::InputKind;
    const auto input_at = cfg_.frame_time_override ? cfg_.frame_time_override(input_frame_seq_)
                                                   : AnimationClock::Clock::now();
    const double now_sec = std::chrono::duration<double>(input_at.time_since_epoch()).count();
    shell_.archive_lit_session(0);

    const auto step = prompt_file_step(input.read_failed, !input.files.empty(), input.image_bytes > 0,
                                       !input.text.empty());
    const bool paste = input.kind == InputKind::paste;
    const char* which = paste ? "paste" : "drop";
    // A paste's old line goes before this one is said. A drop leaves the line that was already there until this
    // replaces it. Text stays on route_input, which already did this.
    if (paste && (step == PromptFileStep::Failed || step == PromptFileStep::Files || step == PromptFileStep::Image)) {
        const auto* shown = shell_.tab_strip().active_tab();
        if (shown != nullptr && shown->group == window::TabGroup::Ai)
            shell_.problem_lines().person_acted(shown->session_id);
    }

    bool noted = false;
    auto note = [&](const std::string& text) {
        const auto focused = shell_.focused_composer_session();
        const auto who = focused != 0 ? focused : shown_session();
        if (!noted) shell_.problem_lines().say(who, text);
        else shell_.problem_lines().say_too(who, text);
        noted = true;
    };
    auto could_not = [&](const std::string& name) {
        note(std::string("nexus-window: ") + which + " " + name + ": could not read");
    };
    auto no_prompt = [&](const std::string& name) {
        note(std::string("nexus-window: ") + which + " " + name + ": no prompt");
    };

    const auto sid = shell_.focused_composer_session();
    bool ended = false;
    auto attach = [&](std::string name, const std::string& bytes) {
        if (!ended) {
            shell_.end_prompt_history();
            ended = true;
        }
        window::QuotedImageRef ref;
        ref.path = std::move(name);
        ref.original_bytes.assign(bytes.begin(), bytes.end());
        ref.header = window::inspect_image_header(ref.original_bytes);
        shell_.draft_for_session(sid).quoted_images.push_back(std::move(ref));
    };

    switch (step) {
    case PromptFileStep::Failed:
        note(std::string("nexus-window: ") + which + ": could not be read");
        break;
    case PromptFileStep::Nothing:
        break;
    case PromptFileStep::Text:
        if (!input.text.empty()) (void)shell_.insert_committed_text(input.text, now_sec);
        break;
    case PromptFileStep::Files:
        for (const std::string& path : input.files) {
            const std::string name = last_component(path);
            const std::string shown_name = name.empty() ? path : name;
            if (sid == 0) {
                no_prompt(shown_name);
                continue;
            }
            if (unnamed(name)) {
                could_not(shown_name);
                continue;
            }
            // read_file refuses anything past the cap, and a symlink, and does not remove the file.
            std::string bytes;
            const auto read = core::platform::read_file(path, kMaxAttachmentBytes, bytes);
            if (!read.ok() || bytes.empty()) {
                could_not(name);
                continue;
            }
            attach(name, bytes);
        }
        break;
    case PromptFileStep::Image: {
        const char* const kName = "pasted-image.png";
        if (sid == 0) {
            no_prompt(kName);
            break;
        }
        // Larger than one attachment: do not keep a prefix. The handle is closed when this returns.
        std::string bytes;
        bool ok = image.valid() && input.image_bytes <= kMaxAttachmentBytes;
        if (ok) {
            bytes.resize(static_cast<std::size_t>(input.image_bytes));
            std::size_t filled = 0;
            while (filled < bytes.size()) {
                std::size_t got = 0;
                const auto read = core::platform::read_some(image, bytes.data() + filled, bytes.size() - filled, got);
                if (!read.ok() || got == 0 || got > bytes.size() - filled) {
                    ok = false;
                    break;
                }
                filled += got;
            }
            ok = ok && filled == bytes.size() && !bytes.empty();
        }
        if (!ok) could_not(kName);
        else attach(kName, bytes);
        break;
    }
    }
    checkpoint_composers();
}

}  // namespace nexus::app::engine
