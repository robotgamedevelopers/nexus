#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"
#include "app/sync/session_info.h"

#include <ctime>

namespace nexus::app::engine::window_sections {

namespace {

// A time as this machine's clock reads it, in parts: which words it is told in is the game's. Empty for none.
std::string local_parts(std::uint64_t unix_seconds) {
    if (unix_seconds == 0) return {};
    const auto t = static_cast<std::time_t>(unix_seconds);
    std::tm at{};
#if defined(_WIN32)
    if (localtime_s(&at, &t) != 0) return {};
#else
    if (localtime_r(&t, &at) == nullptr) return {};
#endif
    return "{\"weekday\":" + std::to_string(at.tm_wday) + ",\"day\":" + std::to_string(at.tm_mday) +
           ",\"month\":" + std::to_string(at.tm_mon) + ",\"year\":" + std::to_string(at.tm_year + 1900) +
           ",\"hour\":" + std::to_string(at.tm_hour) + ",\"minute\":" + std::to_string(at.tm_min) + "}";
}

}  // namespace

std::string session(const WindowStateInput& in) {
    namespace jl = nexus::starlark::detail;
    const auto* tab = in.shell.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai || tab->session_id == 0) return "{}";
    std::string out = "{\"id\":\"" + std::to_string(tab->session_id) + "\",\"ai\":" + jl::json_escape(tab->title) +
                      ",\"hide\":" + (in.shell.hide_mode() ? "true" : "false");
    if (const auto credits = in.shell.out_of_credits_for_session(tab->session_id)) {
        out += ",\"credits\":{\"account\":" + jl::json_escape(credits->account);
        const std::string resets = local_parts(credits->reset_at);
        out += resets.empty() ? "}" : ",\"resets\":" + resets + "}";
    }
    // A model at its limit, whose choice waits (v1.0.80 src/frame_host.cpp currentLimit): the keys of window_rules.star's
    // limit_offer, and the request and account an answer names. `waiting` is for the answer on its way, which no act
    // sends yet.
    if (const auto limit = in.sync != nullptr ? sync::read_replicated_session_limit(*in.sync, tab->session_id) : std::nullopt) {
        out += ",\"limit_offer\":{\"request\":\"" + std::to_string(limit->request) + "\",\"owner\":" + jl::json_escape(limit->owner) +
               ",\"account\":" + jl::json_escape(limit->account) + ",\"model\":" + jl::json_escape(limit->model) +
               ",\"waiting\":false,\"connected\":" + (in.sync->ready() ? "true}" : "false}");
    }
    // What the hand-drawn window says over the conversation (a driver that stopped, a turn that failed, a prompt whose
    // delivery is not known, a sign-in to do): the picture's top is not shown while the conversation is drawn here. That
    // the credits are out has its own bubble, beside it.
    const auto* status = in.shell.session_status_for(tab->session_id);
    const bool credits_alone = status != nullptr && status->credits_out && !status->uncertain_dispatch && !status->sign_in_held;
    if (const auto banner = in.shell.session_status_banner_for(tab->session_id); banner && banner->active && !credits_alone) {
        out += ",\"problem\":" + jl::json_escape(banner->summary);
    }
    return out + "}";
}

}  // namespace nexus::app::engine::window_sections
