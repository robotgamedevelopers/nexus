// The order the person last left the AI tabs in, kept across launches in the window's own home (the form is
// v1.0.80's tab-order.txt, src/tab_order.h; v1's own file is not read from here). The AIs the file names stand in its order as they arrive, and
// those it does not follow in the server's. It is written when a tab was moved: an AI that went or came changes nothing,
// so one that returns has its place again until the person next moves a tab.
#pragma once

#include "app/window/chrome.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <iterator>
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

    // The strip as the server's AIs left it: only a tab moved from here is the person's order.
    void seen(const window::TabStrip& strip) { seen_ = ais(strip); }

    [[nodiscard]] core::platform::Status save(const window::TabStrip& strip) {
        auto now = ais(strip);
        if (both(seen_, now) == both(now, seen_)) return {};
        // Once a move, written or not (v1: frame_host.h moved): a disk that refuses it is not asked again at every input.
        seen_ = now;
        std::string text = std::string(kHeader) + "\n";
        for (const auto& name : now) text += name + "\n";
        const auto status = core::platform::durable_replace(path_, text.data(), text.size());
        if (status.ok()) names_ = std::move(now);
        return status;
    }

private:
    static constexpr std::string_view kHeader = "nexus tab order 1";
    static constexpr std::size_t kMaxBytes = 1024u * 1024u;

    static bool parse(std::string_view text, std::vector<std::string>& names) {
        if (text.substr(0, kHeader.size()) != kHeader) return false;
        text.remove_prefix(kHeader.size());
        if (!text.empty() && text.front() != '\n') return false;   // another version
        while (!text.empty()) {
            const auto end = std::min(text.find('\n'), text.size());
            if (end != 0) names.emplace_back(text.substr(0, end));
            text.remove_prefix(std::min(end + 1, text.size()));
        }
        return true;
    }

    // The names of the AIs' tabs, in the order they stand.
    static std::vector<std::string> ais(const window::TabStrip& strip) {
        std::vector<std::string> names;
        for (const auto& tab : strip.tabs()) {
            if (tab.group != window::TabGroup::Ai || tab.ai_opened_secondary) continue;
            if (tab.title.find('\n') != std::string::npos) continue;   // no AI's name; a line of the file cannot hold it
            names.push_back(tab.title);
        }
        return names;
    }

    // Those of `names` that `others` has too, in `names`'s order.
    static std::vector<std::string> both(const std::vector<std::string>& names, const std::vector<std::string>& others) {
        std::vector<std::string> out;
        std::copy_if(names.begin(), names.end(), std::back_inserter(out), [&](const std::string& name) {
            return std::find(others.begin(), others.end(), name) != others.end();
        });
        return out;
    }

    // A name's first place in the file; past its end for one it does not name.
    std::size_t place(const std::string& name) const {
        return static_cast<std::size_t>(std::find(names_.begin(), names_.end(), name) - names_.begin());
    }

    std::string path_;
    std::vector<std::string> names_;   // the file's
    std::vector<std::string> seen_;    // the strip's, when it was last filled or saved
};

}  // namespace nexus::app::engine
