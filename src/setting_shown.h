// What the window shows for a session's model and effort from the press of /model or /effort, before the server answers
// (Glenn, 2026-12-02: every visual change driven by input happens on the input event, never after a server round
// trip). Only a value the session's catalog lists is shown ahead: the same choices the picker offers and the server's
// conversation policy (policy/rules/server/conversation.star) applies as they are. Anything else (a family name the
// server resolves, a typo it refuses) waits for the server's answer, so the label never shows a name it then changes.
// No OS, no time: FrameHost::noteSetting keeps the result until the server's state takes the action.

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

#include "pr/json.h"

namespace nexus {

struct SettingShown {
    std::string model, effort;  // empty: the server's, unchanged
};

namespace setting_shown_detail {

inline bool listed(const PrJson* d, PrJsonValueIndex array, std::string_view value) {
    if (array == kPrJsonMissing || prJsonKind(d, array) != PrJsonKind_Array) return false;
    for (std::uint32_t i = 0; i < prJsonCount(d, array); ++i) {
        const auto s = prJsonString(d, prJsonElement(d, array, i));
        if (s.data && std::string_view(s.data, s.size) == value) return true;
    }
    return false;
}

} // namespace setting_shown_detail

// `catalog` is the session's catalog as the server sends it ({"models": {name: [effort, ...]}, ...}), `model` the
// session's model now, `text` the prompt sent. Nothing when the text is no /model or /effort the catalog lists.
inline std::optional<SettingShown> settingShown(std::string_view catalog, std::string_view model, std::string_view text) {
    std::istringstream words{std::string(text)};
    std::string command, first, second, extra;
    words >> command >> first >> second >> extra;
    if ((command != "/model" && command != "/effort") || first.empty() || !extra.empty()) return std::nullopt;
    if (command == "/effort" && !second.empty()) return std::nullopt;
    if (catalog.empty()) return std::nullopt;
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    PrJson* d = doc.get();
    if (!prJsonParse(d, PrStringView{catalog.data(), catalog.size()}, nullptr) || prJsonKind(d, 0) != PrJsonKind_Object)
        return std::nullopt;
    const auto models = prJsonMember(d, 0, PrStringView{"models", 6});
    if (models == kPrJsonMissing || prJsonKind(d, models) != PrJsonKind_Object) return std::nullopt;
    const auto effortsOf = [&](std::string_view name) {
        return prJsonMember(d, models, PrStringView{name.data(), name.size()});
    };
    if (command == "/effort") {
        if (!setting_shown_detail::listed(d, effortsOf(model), first)) return std::nullopt;
        return SettingShown{{}, first};
    }
    const auto efforts = effortsOf(first);
    if (efforts == kPrJsonMissing) return std::nullopt;
    if (!second.empty() && !setting_shown_detail::listed(d, efforts, second)) return std::nullopt;
    return SettingShown{first, second};
}

} // namespace nexus
