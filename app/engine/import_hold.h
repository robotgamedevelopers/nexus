// The hold an import puts on v2: until the person says go, no AI of an imported server starts, nothing is sent to one, no
// timer fires and no login is used. What was waiting in v1 (a queued prompt, held mail, a timer that is due) would else run
// at the server's first look, before anybody has seen whether all is here; and a login v2 renews is spent for v1. Up to the
// person's word, going back to v1 costs nothing.
//
// It is one record of the store, written with the imported sessions (app/migration/importer_sessions.cpp), so an import
// opened by any path is held. The file kImportGoFile in the state directory ends it: the engine sees it at its next look or
// its next open, erases the record, then the file. Once: with no record the file means nothing.
//
// No login of v1's is copied into an AI's home either, by an open or by a look at its wall (wall_enforcer.h
// seed_harness_login_once); the import brought its own. Nor is an imported memory moved into its AI's home (imported_memory.h): it is used where it is until the next open after.
//
// While it stands (UnifiedServerEngine::tick_bus) the sessions are shown and their drivers are not polled, the bus is not
// ticked, an archived session they load opens and a new one is made (its opening prompt waits), what the person types waits in the store, and DriverSessionManager::start_driver refuses whoever asks.
#pragma once

namespace nexus::app::engine {

inline constexpr const char* kImportHoldKind = "import.hold";
inline constexpr const char* kImportHoldKey = "state";
inline constexpr const char* kImportGoFile = "ais-may-start";

}  // namespace nexus::app::engine
