// The marks of app/sync/attention.h on the wire (v1.0.80 SessionView::attention, Sessions::viewing and
// Sessions::terminalEpoch; src/sync/sessions.h). Three kinds, written by the server alone (app/engine/attention_facts.h):
//   session_attention  a session's mark, under its id; no record is no mark
//   window_view        the session the server holds a window to view, under that window's public name; no record is none
//   server_run         the run of the server, under "run": drawn anew each time it opens, so that a window's notifier
//                      forgets the seqs of the run before (AttentionNotifier::serverRun)
// None outlives a run: the server erases them all when it opens.
#pragma once

#include "attention.h"
#include "store.h"

#include <cstdint>
#include <string>

namespace nexus::app::sync {

inline constexpr const char* kKindAttention = "session_attention";
inline constexpr const char* kKindWindowView = "window_view";
inline constexpr const char* kKindServerRun = "server_run";
inline constexpr const char* kServerRunKey = "run";

// The window's word of what it views (v1 ActionKind::View), a sync command: encode_attention_number of a session id, 0 for
// none. Its answer is the name under which the server keeps it, the key of its window_view record.
inline constexpr const char* kCmdWindowView = "window.view";

struct AttentionRecord {
    std::uint64_t session_id = 0;
    AttentionMark mark;
    // With Failed: the error's code (session_status error_code), which the window's Starlark words; the mark's text is
    // then empty, as a sentence is never made here.
    std::string code;
    bool operator==(const AttentionRecord& o) const {
        return session_id == o.session_id && mark == o.mark && code == o.code;
    }
};

[[nodiscard]] const char* attention_reason_name(AttentionReason r) noexcept;
[[nodiscard]] store::Bytes encode_attention_record(const AttentionRecord& rec);
[[nodiscard]] bool decode_attention_record(store::ByteSpan data, AttentionRecord& out);
// The one number of a window_view (a session id) or a server_run record.
[[nodiscard]] store::Bytes encode_attention_number(std::uint64_t value);
[[nodiscard]] bool decode_attention_number(store::ByteSpan data, std::uint64_t& out);

}  // namespace nexus::app::sync
