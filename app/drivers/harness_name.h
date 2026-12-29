#pragma once

// A harness's name for the session it is in, taken from the lines v1 reads
// (drivers/rpc/nexus_rpc/harness_name.py). The store keeps it; this only says what the line meant.

#include "json.h"

#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::drivers {

// ASCII whitespace and U+2028 / U+2029 become one space. Other control bytes are dropped. Ends are cut.
std::string collapse_harness_name(std::string_view raw);

// thread/start and thread/resume: the thread's name only when it is a non-empty string. Null or missing says nothing.
std::optional<std::string> codex_thread_name(const JsonValue& thread);

// thread/name/updated for this thread. A string is that name; anything else, including null, clears it.
// Another thread, or any other method, says nothing.
std::optional<std::string> codex_name_of(std::string_view method, const JsonValue* params, std::string_view session_id);

// session/nameChanged for this session. A string is that name; anything else, including a missing name, clears it.
// Another session, or any other method, says nothing.
std::optional<std::string> muse_name_of(std::string_view method, const JsonValue* params, std::string_view session_id);

// session/update session_info_update for this session, when title is present. A string is that name;
// null or another type clears it. No title, another session, or another update says nothing.
std::optional<std::string> acp_title_of(std::string_view method, const JsonValue* params, std::string_view session_id);

}  // namespace nexus::app::drivers
