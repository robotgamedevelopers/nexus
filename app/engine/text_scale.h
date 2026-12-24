// The text scale the person last chose with Command-plus and Command-minus, kept across launches in the window's own home
// (v1.0.80: src/tab_order.h, text-scale.txt, whose form this is): whole steps from 1, negative for smaller. How large a
// step is, how far they go and where a window begins are the game's (scripts/views/window_config.star text_scale).
#pragma once

#include "core/platform/platform.h"

#include <charconv>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::app::engine {

// The most digits of a saved number of steps: far past any range, and short of overflowing (v1.0.80: kMaxStepDigits).
inline constexpr int kMaxTextSteps = 999999;

class TextScale {
public:
    explicit TextScale(std::string path) : path_(std::move(path)) {}

    // nullopt in `steps` when none was saved.
    [[nodiscard]] core::platform::Status load(std::optional<int>& steps) {
        namespace cp = core::platform;
        steps.reset();
        std::string text;
        const auto status = cp::read_file(path_, 4096, text);
        if (status.code == cp::Code::not_found) return {};
        if (!status.ok()) return status;
        if (!parse(text, steps)) return {cp::Code::invalid, 0, path_ + " is not a text scale; deleting it resets the scale"};
        saved_ = steps;
        return {};
    }

    // Writes what changed since. A disk that refuses it is not asked again until the next change.
    [[nodiscard]] core::platform::Status save(const std::optional<int>& steps) {
        if (!steps || steps == saved_) return {};
        saved_ = steps;
        const std::string text = std::string(kHeader) + "\n" + std::to_string(*steps) + "\n";
        return core::platform::durable_replace(path_, text.data(), text.size());
    }

private:
    static constexpr std::string_view kHeader = "nexus text scale 1";

    static bool parse(std::string_view text, std::optional<int>& steps) {
        if (text.substr(0, kHeader.size()) != kHeader || text.size() <= kHeader.size() || text[kHeader.size()] != '\n') return false;
        text.remove_prefix(kHeader.size() + 1);
        text = text.substr(0, text.find('\n'));
        int value = 0;
        const auto* end = text.data() + text.size();
        const auto read = std::from_chars(text.data(), end, value);
        if (text.empty() || read.ec != std::errc{} || read.ptr != end || value > kMaxTextSteps || value < -kMaxTextSteps) return false;
        steps = value;
        return true;
    }

    std::string path_;
    std::optional<int> saved_;
};

}  // namespace nexus::app::engine
