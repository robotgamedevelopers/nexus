#include "sync.h"
#include "session_cursor.h"

namespace nexus::app::sync::test {

int verify_include_order_sync_first() {
    SessionProjectionInput input{};
    input.session_id = 2u;
    SyncedTranscriptEntry entry{};
    entry.entry_seq = 2u;
    entry.turn_id = 1u;
    entry.text = "order-b";
    input.transcript_entries.push_back(entry);
    auto* fn = &read_replicated_session_transcript;
    return (fn != nullptr && input.transcript_entries.size() == 1u) ? 1 : 0;
}

}  // namespace nexus::app::sync::test
