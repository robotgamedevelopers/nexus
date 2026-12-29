#include "app/engine/window_state.h"

#include "app/engine/window_secrets.h"
#include "app/starlark/json_lite.h"
#include "app/sync/session_info.h"
#include "app/sync/sync.h"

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
        // The shell knows that they are out; on which account and until when is the server's own record.
        sync::SessionCreditsRecord facts;
        if (in.sync != nullptr) facts = sync::read_replicated_session_credits(*in.sync, tab->session_id).value_or(facts);
        if (!facts.out) facts = {tab->session_id, true, credits->reset_at, credits->account};
        out += ",\"credits\":{\"account\":" + jl::json_escape(facts.account) + ",\"email\":" + jl::json_escape(facts.account_email) +
               ",\"label\":" + jl::json_escape(facts.account_label);
        const std::string resets = local_parts(facts.reset_at);
        out += resets.empty() ? "}" : ",\"resets\":" + resets + "}";
    }
    // What the hand-drawn window says over the conversation (a driver that stopped, a turn that failed, a prompt whose
    // delivery is not known, a sign-in to do): the picture's top is not shown while the conversation is drawn here. That
    // the credits are out has its own bubble, beside it.
    const auto* status = in.shell.session_status_for(tab->session_id);
    const bool credits_alone = status != nullptr && status->credits_out && !status->uncertain_dispatch && !status->sign_in_held;
    if (const auto banner = in.shell.session_status_banner_for(tab->session_id); banner && banner->active && !credits_alone) {
        out += ",\"problem\":" + jl::json_escape(banner->summary);
    }
    if (in.sync != nullptr && sync::read_replicated_session_compacting(*in.sync, tab->session_id)) out += ",\"compacting\":true";
    // The goal its AI works at, while it has one.
    if (in.sync != nullptr) {
        if (const auto goal = sync::read_replicated_session_goal(*in.sync, tab->session_id)) {
            out += ",\"goal\":" + jl::json_escape(goal->goal);
        }
    }
    const auto& notes = in.shell.prompt_notes();
    if (const auto image = notes.image(tab->session_id); !image.empty()) out += ",\"image_not_copied\":" + jl::json_escape(image);
    if (const auto& cut = notes.cut(); cut && cut->session == tab->session_id) {
        out += ",\"cut\":{\"omitted\":" + std::to_string(cut->omitted) + ",\"given\":" + std::to_string(cut->given) + "}";
    }
    if (const auto said = in.shell.problem_lines().of(tab->session_id); !said.empty()) out += ",\"said\":" + jl::json_escape(said);
    // What a sign-in's notice does not say itself (scripts/views/secret_words.star notice_text): the code the person types on
    // the vendor's page.
    if (in.secrets != nullptr && in.sync != nullptr && in.secrets->in_a_sign_in()) {
        const auto info = sync::read_replicated_session_info(*in.sync, tab->session_id);
        const std::string code = info ? in.secrets->device_code(info->account) : std::string();
        if (!code.empty()) out += ",\"device_code\":" + jl::json_escape(code);
    }
    return out + "}";
}

}  // namespace nexus::app::engine::window_sections
