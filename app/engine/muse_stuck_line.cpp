#include "app/engine/muse_stuck_line.h"

#include "app/drivers/muse_spawns.h"
#include "app/drivers/wall_spec.h"
#include "app/starlark/json_lite.h"

#include <cstdio>

namespace nexus::app::engine {

bool say_muse_stuck_line(drivers::DriverSessionManager& drivers, const starlark::StarlarkHost* starlark,
                         const std::string& session_id, std::uint64_t now_ms) {
    const drivers::SessionSnapshot* snap = drivers.session(session_id);
    const drivers::HarnessAdapter* adapter = drivers.adapter(session_id);
    if (snap == nullptr || adapter == nullptr || snap->config.harness != drivers::Harness::Muse) return false;
    if (!adapter->muse_stuck_ready() || snap->open_turn == 0) return false;
    if (starlark == nullptr) {
        std::fprintf(stderr, "nexus engine: session %s owes the Muse stuck line, and no Starlark host gives its words\n",
                     session_id.c_str());
        return false;
    }
    // Muse's own error text, as the driver matched it, and Muse's slots, the root's own among them.
    const std::string args = "[" + drivers::JsonValue(std::string(drivers::kMuseAdmissionConflict)).dump() + "," +
                             std::to_string(drivers::muse_execution_capacity(snap->config.max_subagents)) + "]";
    const auto words = starlark->call(kDriverLinesModule, "muse_stuck_line", args);
    starlark::detail::JsonValue value;
    std::string why;
    if (!words.ok || !starlark::detail::parse_json(words.result_json, value, why) || value.as_string() == nullptr ||
        value.as_string()->empty()) {
        std::fprintf(stderr, "nexus engine: no words for the Muse stuck line of session %s: %s\n", session_id.c_str(),
                     words.ok ? "the call gave no text" : words.error.c_str());
        return false;
    }
    return drivers.say_muse_stuck_line(session_id, *value.as_string(), now_ms);
}

} // namespace nexus::app::engine
