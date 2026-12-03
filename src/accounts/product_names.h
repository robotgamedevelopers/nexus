#pragma once
// The names a person knows each harness by (docs/accounts.md, "An AI's name"): what the primary conversation's tab and
// an AI added with no name are called, how a tab shows a second one, and the sign-in card's product. Header only and
// pure, for the server and the window alike. kProducts is the one table: a sixth harness is one line here.
#include <array>
#include <string>
#include <string_view>
#include <utility>

namespace nexus::accounts {

// Glenn, 2026-12-01: "Claude", "ChatGPT", "Gemini", "Grok", "Muse", each the name according to its harness. And
// (2026-12-02: "You could have an AI provider called "Mock"") the Mock provider, for testing with no AI account
// (docs/setup.md, "Testing without an AI account").
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 6> kProducts{{
    {"claude", "Claude"}, {"codex", "ChatGPT"}, {"antigravity", "Gemini"}, {"grok", "Grok"}, {"muse", "Muse"},
    {"mock", "Mock"}}};

// The Mock provider's harness, and the address its accounts are shown by: <account>@localhost, never a real one, so
// that a Mock account is never taken for a real login.
inline constexpr std::string_view kMockHarness = "mock";
inline std::string mockAddress(std::string_view account) { return std::string(account) + "@localhost"; }
// The address an account set up with no email is given: a Mock account's mockAddress, every other none.
inline std::string defaultEmail(std::string_view provider, std::string_view account) {
    return provider == kMockHarness ? mockAddress(account) : std::string();
}

// The product a person knows a harness by: Claude, ChatGPT for Codex, Gemini for Antigravity, Grok, Muse; "" for one
// nexus does not know.
inline std::string_view productName(std::string_view harness) {
    for (const auto& [h, product] : kProducts) {
        if (h == harness) return product;
    }
    return {};
}

// How a tab shows the AI `name`: a second, third ... AI of a product, whose name is "<Product>-<n>" (n from 2, no
// leading zero), as "<Product> <n>"; every other name as it is. The name itself, never the shown text, is what the
// AI's directories, its bus name and every file use, so a space never reaches a path or an argv.
inline std::string shownAIName(std::string_view name) {
    const std::size_t dash = name.rfind('-');
    if (dash == std::string_view::npos || dash + 1 >= name.size() || name[dash + 1] == '0') return std::string(name);
    for (std::size_t i = dash + 1; i < name.size(); ++i) {
        if (name[i] < '0' || name[i] > '9') return std::string(name);
    }
    const std::string_view base = name.substr(0, dash);
    for (const auto& entry : kProducts) {
        if (entry.second == base) return std::string(base) + " " + std::string(name.substr(dash + 1));
    }
    return std::string(name);
}

} // namespace nexus::accounts
