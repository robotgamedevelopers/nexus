#include "server/driver_messages.h"

#include <array>
#include <utility>

namespace nexus::server {

namespace {

constexpr std::string_view kLauncherPrefix = "nexus driver policy: ";

} // namespace

std::string DriverMessages::id(std::string_view code, std::string_view cause) {
    std::string why;
    auto id = policy::driverFailure(packaged_, {}, code, cause, why);
    if (id.empty()) return std::string(kUnrecognized);
    return id;
}

MessageShown driverMessageShown(std::string_view id) {
    if (id == "server_stopping" || id == "session_fresh") return MessageShown::Quiet;
    for (const std::string_view shown : {"conversation_not_resumed", "model_unavailable", "effort_unavailable",
                                         "setting_refused", "image_not_seen", "extra_usage", "toolbox_failed"}) {
        if (id == shown) return MessageShown::Shown;
    }
    return MessageShown::Broken;
}

std::vector<std::string> DriverMessages::ids() {
    return policy::driverFailureIds(packaged_);
}

std::string causeInWords(std::string_view cause) {
    if (cause.substr(0, kLauncherPrefix.size()) == kLauncherPrefix) cause.remove_prefix(kLauncherPrefix.size());
    std::string out(cause);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

std::string harnessName(std::string_view harness) {
    static constexpr std::array<std::pair<std::string_view, std::string_view>, 6> kNames{{
        {"claude", "Claude"}, {"codex", "Codex"}, {"antigravity", "Antigravity"}, {"grok", "Grok"}, {"muse", "Muse"},
        {"mock", "Mock"}}};
    for (const auto& [key, name] : kNames) {
        if (harness == key) return std::string(name);
    }
    if (harness.empty()) return "harness";
    std::string out(harness);
    if (out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

} // namespace nexus::server
