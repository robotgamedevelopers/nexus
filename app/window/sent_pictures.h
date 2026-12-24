// The images this window sent with the person's messages, kept from the press and drawn above the message's own bubble,
// and what such a message showed before its files had places. v1.0.80's View::sentPictures and attachmentLabels
// (src/view.h :622, :663; src/view.cpp :11469-11493), by session where v1 has the tab.
//
// The window's own copy: nothing is asked of the server. The oldest go past kMost, and their messages then show the path
// alone, as in a window that did not send them.
#pragma once

#include "transcript.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::window {

struct SentPicture {
    std::shared_ptr<const std::string> bytes;
    std::uint32_t width_px = 0, height_px = 0;
    std::uint64_t order = 0;
};

class SentPictures {
public:
    static constexpr std::size_t kMost = 32;

    // The picture the message's line `line` stands for: a file's marker while it uploads, its place once it is there.
    // Bytes that are no image a reply could show are kept by nobody, and their line stays words.
    void keep(std::uint64_t session, std::string line, const std::vector<std::uint8_t>& bytes) {
        ImageHeader header;
        if (!image_refusal(bytes, header).empty()) return;
        keep(session, std::move(line),
             SentPicture{std::make_shared<const std::string>(bytes.begin(), bytes.end()), header.width_px, header.height_px});
    }
    // The file under `marker` has its place: the same picture, so what is loaded of it is drawn on.
    void placed(std::uint64_t session, const std::string& marker, std::string place) {
        if (const auto* held = find(session, marker)) keep(session, std::move(place), SentPicture(*held));
    }
    const SentPicture* find(std::uint64_t session, std::string_view line) const {
        const auto at = pictures_.find({session, std::string(line)});
        return at == pictures_.end() ? nullptr : &at->second;
    }
    // A sending bubble ended: the pictures of its lines go, and those held by a place stay.
    void forget(std::uint64_t session, std::string_view text) {
        for (std::size_t start = 0; start <= text.size();) {
            const auto end = std::min(text.find('\n', start), text.size());
            pictures_.erase({session, std::string(text.substr(start, end - start))});
            start = end + 1;
        }
    }

    // The message the server was sent, its files' places in it, is what the person saw as `shown`.
    void label(std::uint64_t session, std::string sent, std::string shown) {
        labels_.insert_or_assign({session, std::move(sent)}, std::move(shown));
    }
    std::string words(std::uint64_t session, const std::string& text) const {
        const auto at = labels_.find({session, text});
        return at == labels_.end() ? text : at->second;
    }

private:
    void keep(std::uint64_t session, std::string line, SentPicture picture) {
        picture.order = ++kept_;
        pictures_.insert_or_assign({session, std::move(line)}, std::move(picture));
        while (pictures_.size() > kMost) {
            pictures_.erase(std::min_element(pictures_.begin(), pictures_.end(), [](const auto& a, const auto& b) {
                return a.second.order < b.second.order;
            }));
        }
    }

    std::map<std::pair<std::uint64_t, std::string>, SentPicture> pictures_;
    std::map<std::pair<std::uint64_t, std::string>, std::string> labels_;
    std::uint64_t kept_ = 0;
};

}  // namespace nexus::app::window
