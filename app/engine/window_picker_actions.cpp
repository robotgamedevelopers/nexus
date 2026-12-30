#include "app/engine/window_picker_actions.h"

#include "app/engine/engine.h"
#include "app/engine/window_secrets.h"
#include "app/engine/window_state.h"
#include "app/sync/session_action.h"

#include <charconv>
#include <utility>
#include <variant>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;

const std::string* named_text(const jl::JsonValue& action, const char* name, std::string& why) {
    const auto& object = *action.as_object();
    const auto found = object.find(name);
    const auto* text = found == object.end() ? nullptr : found->second.as_string();
    if (text != nullptr && !text->empty()) return text;
    why = std::string("it needs a ") + name;
    return nullptr;
}

bool on_a_session(const WindowActionContext& c, std::string& why) {
    if (c.engine != nullptr && c.engine->shown_session() != 0) return true;
    why = "no session is shown";
    return false;
}

// One that cannot be sent is said to the person, as one the server declines is (session_actions.cpp).
bool asked(const WindowActionContext& c, const char* command, const sync::Status& status) {
    if (!status.is_ok()) c.engine->act_refused(c.engine->shown_session(), command, status.message);
    return true;
}

}  // namespace

bool picker_open(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* kind = named_text(action, "kind", why);
    if (kind == nullptr) return false;
    // The archived sessions stand as they were when it opened, as v1's rows did: none moves under the light.
    std::string rows;
    const auto* tab = c.shell.tab_strip().active_tab();
    if (*kind == "load" && tab != nullptr) rows = window_sections::archived_sessions_json(c.sync, tab->title);
    if (c.shell.open_picker(*kind, std::move(rows)).is_ok()) return true;
    why = "no AI's session is in front";
    return false;
}

bool picker_point(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* value = named_text(action, "value", why);
    if (value == nullptr) return false;
    if (c.shell.point_picker(*value)) return true;
    why = "no picker is open";
    return false;
}

bool picker_close(const WindowActionContext& c, const jl::JsonValue&, std::string&) {
    c.shell.close_picker();
    return true;
}

bool enter_command(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* text = named_text(action, "text", why);
    if (text == nullptr || !on_a_session(c, why)) return false;
    c.engine->enter_command(*text, c.now_s);
    return true;
}

bool command_ran(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    if (!on_a_session(c, why)) return false;
    const auto& object = *action.as_object();
    const auto remember = object.find("remember");
    c.engine->command_ran(remember != object.end() && remember->second == jl::JsonValue(true));
    return true;
}

bool load_session(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* text = named_text(action, "id", why);
    if (text == nullptr || !on_a_session(c, why)) return false;
    std::uint64_t id = 0;
    const auto read = std::from_chars(text->data(), text->data() + text->size(), id);
    if (read.ec != std::errc{} || read.ptr != text->data() + text->size() || id == 0) {
        why = "that is no session's id";
        return false;
    }
    return asked(c, sync::kCmdSessionLoad, c.engine->load_session(id));
}

bool new_session(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    if (!on_a_session(c, why)) return false;
    const auto& object = *action.as_object();
    const auto found = object.find("name");
    const auto* name = found == object.end() ? nullptr : found->second.as_string();
    return asked(c, sync::kCmdSessionNew, c.engine->new_session(name != nullptr ? *name : std::string()));
}

bool close_session(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    if (!on_a_session(c, why)) return false;
    // /close confirm closes the AI's last session too, for a fresh one (v1.0.80 src/frame_host.cpp closeSession).
    const auto& object = *action.as_object();
    if (const auto confirmed = object.find("confirmed"); confirmed != object.end() && confirmed->second == jl::JsonValue(true))
        return asked(c, sync::kCmdSessionClose, c.engine->send_session_action(sync::kCmdSessionClose, c.engine->shown_session()));
    return asked(c, sync::kCmdSessionClose, c.engine->close_shown_session());
}

bool set_account(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* name = named_text(action, "name", why);
    if (name == nullptr || !on_a_session(c, why)) return false;
    return asked(c, sync::kCmdSessionSetAccount, c.engine->send_session_action(sync::kCmdSessionSetAccount, c.engine->shown_session(), *name));
}

bool vault_open(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* what = named_text(action, "action", why);
    if (what == nullptr || !on_a_session(c, why)) return false;
    const auto& object = *action.as_object();
    const auto text = [&](const char* name) {
        const auto found = object.find(name);
        const auto* said = found == object.end() ? nullptr : found->second.as_string();
        return said != nullptr ? *said : std::string();
    };
    const auto typed = object.find("typed");
    const bool command = typed != object.end() && typed->second == jl::JsonValue(true);
    if (c.shell.painter_cards() && c.engine->open_vault(*what, text("name"))) {
        if (command) c.engine->command_ran(true);
        return true;
    }
    if (command && !text("refused").empty()) {
        c.engine->prompt_notice(text("refused"));
        return true;
    }
    why = "no vault is in front";
    return false;
}

bool vault_point(const WindowActionContext& c, const jl::JsonValue& action, std::string& why) {
    const auto* name = named_text(action, "name", why);
    if (name == nullptr) return false;
    if (c.engine != nullptr && c.engine->secrets() != nullptr && c.engine->secrets()->point_vault(*name)) return true;
    why = "the vault has no such name";
    return false;
}

}  // namespace nexus::app::engine
