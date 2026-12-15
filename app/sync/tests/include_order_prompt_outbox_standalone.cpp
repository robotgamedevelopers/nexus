#include "prompt_outbox.h"

namespace nexus::app::sync::test {

int verify_include_order_prompt_outbox_standalone() {
    SessionProjectionInput input{};
    input.session_id = 3u;
    SyncedTranscriptEntry entry{};
    entry.entry_seq = 3u;
    entry.turn_id = 1u;
    entry.text = "order-c";
    input.transcript_entries.push_back(entry);
    auto* fn = &read_replicated_session_transcript;
    return (fn != nullptr && input.transcript_entries.size() == 1u) ? 1 : 0;
}

}  // namespace nexus::app::sync::test
