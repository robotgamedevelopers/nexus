// The order the person last left the AI tabs in, kept across launches in the window's own home (v1.0.80:
// src/tab_order.h, tab-order.txt, whose text this is). The AIs the file names stand in its order as they arrive, and
// those it does not follow in the server's. It is written when the tabs stand otherwise than it already says: an AI
// that went or came changes nothing, so one that returns has its place again until the person next moves a tab.
#pragma once

#include "app/window/chrome.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::engine {

class TabOrder {
public:
    explicit TabOrder(std::string path) : path_(std::move(path)) {}

    [[nodiscard]] core::platform::Status load() {
        namespace cp = core::platform;
        std::string text;
        const auto status = cp::read_file(path_, kMaxBytes, text);
        if (status.code == cp::Code::not_found) return {};
        if (!status.ok()) return status;
        std::vector<std::string> names;
        if (!parse(text, names)) return {cp::Code::invalid, 0, path_ + " is not a tab order; deleting it resets the order"};
        names_ = std::move(names);
        return {};
    }

    // Puts tabs about to be added in the kept order.
    void arrange(std::vector<window::TabState>& tabs) const {
        std::stable_sort(tabs.begin(), tabs.end(), [this](const auto& a, const auto& b) {
            return place(a.title) < place(b.title);
        });
    }

    [[nodiscard]] core::platform::Status save(const window::TabStrip& strip) {
        std::vector<window::TabState> now;
        for (const auto& tab : strip.tabs()) {
            if (tab.group == window::TabGroup::Ai && !tab.ai_opened_secondary) now.push_back(tab);
        }
        auto kept = now;
        arrange(kept);
        if (std::equal(now.begin(), now.end(), kept.begin(),
                       [](const auto& a, const auto& b) { return a.tab_id == b.tab_id; })) {
            return {};
        }
        std::string text(kHeader);
        std::vector<std::string> names;
        for (const auto& tab : now) {
            if (tab.title.find('\n') != std::string::npos) continue;   // no AI's name; a line of the file cannot hold it
            text += tab.title + "\n";
            names.push_back(tab.title);
        }
        const auto status = core::platform::durable_replace(path_, text.data(), text.size());
        if (status.ok()) names_ = std::move(names);
        return status;
    }

private:
    static constexpr std::string_view kHeader = "nexus tab order 1\n";
    static constexpr std::size_t kMaxBytes = 1024u * 1024u;

    static bool parse(std::string_view text, std::vector<std::string>& names) {
        if (text.substr(0, kHeader.size()) != kHeader) return false;
        text.remove_prefix(kHeader.size());
        while (!text.empty()) {
            const auto end = text.find('\n');
            if (end == std::string_view::npos || end == 0) return false;
            names.emplace_back(text.substr(0, end));
            text.remove_prefix(end + 1);
        }
        return true;
    }

    // A name's first place in the file; past its end for one it does not name.
    std::size_t place(const std::string& name) const {
        return static_cast<std::size_t>(std::find(names_.begin(), names_.end(), name) - names_.begin());
    }

    std::string path_;
    std::vector<std::string> names_;
};

}  // namespace nexus::app::engine
