// What a picker, and a command that opens one, asks of the engine (scripts/views/window_pickers.star), lines of
// app/engine/window_actions.cpp's table. Each returns false with `why` when it was not carried out.
#pragma once

#include "app/engine/window_actions.h"
#include "app/starlark/json_lite.h"

#include <string>

namespace nexus::app::engine {

// {"do": "picker_open", "kind"}: over the page of the AI whose tab is in front, in place of one that is open.
bool picker_open(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "picker_point", "value"}: the row that is lit.
bool picker_point(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "picker_close"}
bool picker_close(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "enter_command", "text"}: `text` entered in the prompt as Return enters it; the draft there is as it was after.
bool enter_command(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "command_ran", "remember"}: the command typed in the prompt did what it does here, so it leaves the prompt; with
// `remember` Up brings it back.
bool command_ran(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "load_session", "id"}: the archived session is open again (app/sync/session_action.h).
bool load_session(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "new_session", "name"}: another session of the AI in front, called `name` where one is given.
bool new_session(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "close_session"}: the session in view is archived, nothing asked; an AI's last one is cleared.
bool close_session(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "set_account", "name"}: the shown session goes on with that account.
bool set_account(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);

// {"do": "vault_open", "action": "names", "show" or "set", "name", "typed", "refused"}: a page of the vault of the AI in
// front. With `typed`, it was a command: it leaves the prompt; where no page opens, `refused` is said and it stays.
bool vault_open(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);
// {"do": "vault_point", "name"}: the name that is lit.
bool vault_point(const WindowActionContext& c, const starlark::detail::JsonValue& action, std::string& why);

}  // namespace nexus::app::engine
