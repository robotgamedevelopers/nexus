// The record kinds a server shows a window: the one list for the local window (Nexus.app's server child)
// and the one for a remote window over a link, so that what the window reads is named in one place and a
// test reads the same list the server uses (swap row t-sp-window-data). Raw driver, bus and outbox records
// are never in either: a window gets the projected view only.
#pragma once

#include "app/engine/ui_layer_store.h"
#include "app/sync/ai_info.h"
#include "app/sync/attention_record.h"
#include "app/sync/prompt_outbox.h"
#include "app/sync/session_cursor.h"
#include "app/sync/dashboards.h"
#include "app/sync/session_info.h"
#include "app/sync/picker_info.h"

#include <string_view>

namespace nexus::app::engine {

// Which server this is: one record, kServerIdentityKey, its id as text. A window's own choices about a server's
// conversations (/quiet) are kept under it.
inline constexpr const char* kServerIdentityKind = "server_identity";
inline constexpr const char* kServerIdentityKey = "id";
// The server's own key for the names it gives windows' commands: in the store, and in no list below.
inline constexpr const char* kWindowNameKeyKind = "window_name_key";

// The kinds both windows read: the roster, the sprint records, the server's dashboards (the tabs at the head of
// every strip, v1.0.80 src/sync/dashboards.h), and each session's projected facts.
// session_name is the person's name (v1.0.80 SessionInfo::name). session_called is the harness's name and the
// prompt's, which the menu shows only when the person has not named the session.
inline bool window_session_record_kind(std::string_view kind) {
    return kind == "roster" || kind == kServerIdentityKind || kind == "sprint" || kind == sync::kKindSessionCursor ||
           kind == sync::kKindSessionMeter || kind == sync::kKindSessionAgents ||
           kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
           kind == sync::kKindSessionPromptQueue || kind == sync::kKindSessionName ||
           kind == sync::kKindSessionCalled ||
           kind == sync::kKindSessionInfo || kind == sync::kKindSessionCredits || kind == sync::kKindSessionGoal ||
           kind == sync::kKindSessionCompacting ||
           kind == sync::kKindDashboards ||
           kind == sync::kKindAiInfo || kind == sync::kKindAttention || kind == sync::kKindServerRun ||
           kind == sync::kKindWindowView || kind == sync::kKindModelCatalog || kind == sync::kKindArchivedSession;
}

// The local window also reads the person's window layer (ui_layer); start_sync_channel still keeps it
// from any window that is not the local roster window.
inline bool local_window_record_kind(std::string_view kind) {
    return window_session_record_kind(kind) || kind == ui_layer_store::kLayerKind;
}

// A remote window also reads the fleet's machines.
inline bool remote_window_record_kind(std::string_view kind) {
    return window_session_record_kind(kind) || kind == "fleet_machine";
}

}  // namespace nexus::app::engine
