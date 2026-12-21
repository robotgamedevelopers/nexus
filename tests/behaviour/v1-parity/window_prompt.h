#pragma once

#include "app/engine/engine.h"
#include "app/sync/prompt_outbox.h"

namespace nexus::app::parity {

// Start at the committed window outbox so ordinary prompts and slash commands take the
// same route as the desktop. Each fixture owns its store and its command sequence.
inline bool submit_window_prompt(engine::UnifiedServerEngine& server, std::uint64_t& seq,
                                 const std::string& sid, const std::string& text) {
    sync::SyncCommand command;
    command.client_id = "fixture";
    command.client_epoch = 1;
    command.cmd_seq = ++seq;
    command.name = sync::kCmdSessionSubmitPrompt;
    std::string id;
    if (!server.store().transact([&](store::Transaction& tx) {
        return sync::enqueue_prompt_in_tx(tx, command, {sid, text}, id);
    }).is_ok()) return false;
    (void)server.tick_bus();
    const auto record = server.store().get(sync::kKindSessionStatus, sid);
    sync::SessionStatusRecord status;
    // The last turn's error (e.g. a sign-in hold) may still be displayed after a
    // successful command. The engine records dispatch failures separately.
    return record && sync::decode_session_status_record(record->value, status) &&
           !status.uncertain_dispatch && status.error_code != "dispatch_failed" &&
           status.error_code != "dispatch_uncertain";
}

}  // namespace nexus::app::parity
