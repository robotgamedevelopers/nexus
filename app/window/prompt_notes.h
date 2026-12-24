// What stands under a conversation about the window's own doing: how much of a paste or a quote was cut to fit the prompt,
// and that an image could not be copied (v1.0.80 src/view.cpp promptCut, cutText and copyImage; View::cut and
// View::problem). WindowShell holds one; the words are the game's (window_transcript.star foot). Pure.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::window {

// The most bytes of `text` within `room`, cut before a character's first byte.
inline std::string_view cut_to_room(std::string_view text, std::size_t room) {
    if (text.size() <= room) return text;
    while (room > 0 && (static_cast<unsigned char>(text[room]) & 0xC0) == 0x80) --room;
    return text.substr(0, room);
}

class PromptNotes {
public:
    struct Cut {
        std::uint64_t session = 0;
        std::size_t omitted = 0, given = 0;
    };

    // `kept` bytes of `given` went into the session's draft, which is now `draft`.
    void cut(std::uint64_t session, std::size_t given, std::size_t kept, std::string draft) {
        cut_ = Cut{session, given - kept, given};
        cut_draft_ = std::move(draft);
    }
    // The line stands for the draft as the cut left it, and goes for good once that draft changes.
    void settle(const std::string& draft) {
        if (cut_ && cut_draft_ != draft) cut_.reset();
    }
    const std::optional<Cut>& cut() const noexcept { return cut_; }

    void image_not_copied(std::uint64_t session, std::string path) { image_ = std::pair{session, std::move(path)}; }
    // The path of the image that could not be copied, empty for none; it goes when the person sends.
    std::string_view image(std::uint64_t session) const {
        return image_ && image_->first == session ? std::string_view(image_->second) : std::string_view();
    }
    void sent(std::uint64_t session) {
        if (image_ && image_->first == session) image_.reset();
    }

private:
    std::optional<Cut> cut_;
    std::string cut_draft_;
    std::optional<std::pair<std::uint64_t, std::string>> image_;
};

}  // namespace nexus::app::window
