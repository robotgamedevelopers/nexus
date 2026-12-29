// The images this window sent with a person's messages, kept from the send, so that the message shows them from its press
// on and nothing is asked of the server (v1.0.80 View::sentPictures and attachmentLabels: src/view.h :662, src/view.cpp
// keepSentPicture, src/frame_host.cpp completeUpload). A message names an image on a line of its own: by its marker while
// the file is on its way, by the path it was placed at once sent. WindowShell holds one. Pure.
#pragma once

#include "../common/image_extent.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::window {

struct SentPicture {
    std::shared_ptr<const std::string> bytes;
    std::uint32_t width_px = 0, height_px = 0;
    std::uint64_t order = 0;
    bool marker = false;
};

class SentPictures {
public:
    // v1's kMaxSentPictures: past it the oldest go, and their messages name them. The markers of what is on its way
    // count while it is.
    static constexpr std::size_t kMost = 32;

    // Nothing for an image whose size is not known, or past v1's bounds on one (checkImage): its line stays. `marker`: the
    // line is of a message on its way, and is forgotten with it.
    void keep(std::uint64_t session, std::string line, std::shared_ptr<const std::string> bytes, std::uint32_t width_px,
              std::uint32_t height_px, bool marker = false) {
        namespace bounds = common::image_extent;
        if (!bytes || bytes->empty() || bytes->size() > bounds::kMaxImageBytes || width_px == 0 || height_px == 0 ||
            width_px > bounds::kMaxImageSide || height_px > bounds::kMaxImageSide ||
            std::uint64_t(width_px) * height_px > bounds::kMaxImagePixels) {
            return;
        }
        pictures_[{session, std::move(line)}] = SentPicture{std::move(bytes), width_px, height_px, ++count_, marker};
        while (pictures_.size() > kMost) {
            pictures_.erase(std::min_element(pictures_.begin(), pictures_.end(), [](const auto& a, const auto& b) {
                return a.second.order < b.second.order;
            }));
        }
    }
    // The markers of messages no longer on their way go, however that ended: sent, refused, cancelled or cut (v1:
    // View::forgetSending). `sending(session, line)` says whether a message still names it.
    template <typename Sending>
    void settle(Sending&& sending) {
        for (auto it = pictures_.begin(); it != pictures_.end();)
            it = it->second.marker && !sending(it->first.first, it->first.second) ? pictures_.erase(it) : std::next(it);
    }
    const SentPicture* find(std::uint64_t session, std::string_view line) const {
        const auto at = pictures_.find({session, std::string(line)});
        return at == pictures_.end() ? nullptr : &at->second;
    }

    // A message sent as `text`, with its files' paths, reads as `shown`, with their markers, as it did on its way.
    void label(std::uint64_t session, std::string text, std::string shown) {
        if (labels_.size() >= kMost * 8) labels_.pop_front();
        labels_.push_back({session, std::move(text), std::move(shown)});
    }
    std::string_view shown(std::uint64_t session, const std::string& text) const {
        for (const auto& label : labels_) {
            if (label.session == session && label.text == text) return label.shown;
        }
        return text;
    }

    std::size_t size() const noexcept { return pictures_.size(); }

private:
    std::map<std::pair<std::uint64_t, std::string>, SentPicture> pictures_;
    struct Label {
        std::uint64_t session = 0;
        std::string text, shown;
    };
    std::deque<Label> labels_;   // oldest first
    std::uint64_t count_ = 0;
};

}  // namespace nexus::app::window
