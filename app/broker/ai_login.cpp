#include "app/broker/ai_login.h"

#include <algorithm>

namespace nexus::app::broker {
namespace {

std::string folded(std::string_view s) {
    std::string out(s);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    return out;
}

template <std::size_t N>
bool listed(const std::array<std::string_view, N>& list, std::string_view name) {
    return std::find(list.begin(), list.end(), name) != list.end();
}

}  // namespace

std::optional<std::string> ai_shell_login_refusal(std::string_view name, std::string_view os_name) {
    std::string key = folded(name);
    while (!key.empty() && key.back() == '.') key.pop_back();  // v1: rstrip(".")
    if (listed(kAiLoginsNever, key)) return std::string(name) + " has no AI shell login.";
    if (listed(kAiLoginsAdminOnly, key)) return std::string(name) + " takes only the admin AI's login.";
    if (folded(os_name) == "darwin") return std::string(name) + " is not on a post-quantum login yet.";
    return std::nullopt;
}

}  // namespace nexus::app::broker
