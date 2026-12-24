// Hide mode as the person left it, kept across launches in the window's own home: v1.0.80's hide-mode.txt, in its form
// (src/tab_order.h loadHideMode, saveHideMode). Nothing saved means hidden, and so does a file that is not one.
#pragma once

#include "core/platform/platform.h"

#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::engine {

class HideModeFile {
public:
    explicit HideModeFile(std::string path) : path_(std::move(path)) {}

    // Whether to start hidden; `status` says what was wrong with a file that is not used.
    [[nodiscard]] bool load(core::platform::Status& status) {
        namespace cp = core::platform;
        std::string text;
        status = cp::read_file(path_, 4096, text);
        if (status.code == cp::Code::not_found) status = {};
        else if (status.ok() && !parse(text, kept_)) {
            status = {cp::Code::invalid, 0, "the saved hide mode " + path_ + " is not used; deleting it resets the mode"};
        }
        return kept_;
    }

    // Written when it changed, once a change: a disk that refuses it is not asked again at every input.
    [[nodiscard]] core::platform::Status save(bool hide) {
        if (hide == kept_) return {};
        kept_ = hide;
        const std::string text = std::string(kHeader) + (hide ? "hide\n" : "show\n");
        return core::platform::durable_replace(path_, text.data(), text.size());
    }

private:
    static constexpr std::string_view kHeader = "nexus hide mode 1\n";

    static bool parse(std::string_view text, bool& hide) {
        if (text.substr(0, kHeader.size()) != kHeader) return false;
        text.remove_prefix(kHeader.size());
        const auto line = text.substr(0, text.find('\n'));
        if (line != "hide" && line != "show") return false;
        hide = line == "hide";
        return true;
    }

    std::string path_;
    bool kept_ = true;
};

}  // namespace nexus::app::engine
