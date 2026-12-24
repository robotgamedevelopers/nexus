// What several import kinds read of v1 (row 5.3): the session store, the notes file and the roster, read through
// V1Source and checked, and the id the import gives v1's server. importer.h is the contract; this is shared reading.
#pragma once

#include "importer.h"
#include "v1_types.h"

#include "../store/store.h"

#include <memory>

#include <string>
#include <string_view>

namespace nexus::app::migration {

// v1's session store, store/snapshot and store/log (v1.0.80 src/store/store.h), replayed as v1 replays it. Neither
// file there: out.present is false and Ok. A store v1 could not read either: Refused, naming the kind.
[[nodiscard]] Status read_v1_session_store(V1Source& v1, std::string_view kind, V1StoreState& out);

// v1's notes, notes/notes (v1.0.80 src/sync/notes.h: wakes, timers and the board). Absent: out.present is false and
// Ok. Unreadable: Refused, naming the kind.
[[nodiscard]] Status read_v1_notes(V1Source& v1, std::string_view kind, V1NotesState& out);

// v1's roster, nexus-config/accounts.json and ais.json (friends.json when there is no ais.json, as the roster kind),
// parsed (the roster kind checks them whole). Both absent:
// present is false and Ok.
[[nodiscard]] Status read_v1_roster(V1Source& v1, std::string_view kind, V1Registry& out, bool& present);

// The id v1's server is carried under, as v2's predecessor (BusState::predecessors). v1.0.80 keeps no server id; the
// one random value it draws once per installation and keeps is its notes store's epoch (src/sync/notes.h
// Notes::epoch, "16 hex digits drawn when its file is begun"). The id is a GUID made from it: the first 128 bits of
// SHA-256("nexus v1 server\n" + epoch), with the version nibble 8 and the RFC 4122 variant bits. The same v1 gives
// the same id on every import. `epoch` must not be empty.
std::string v1_server_id(std::string_view epoch);

// v1 writes its notes file, and with it the epoch, only with its first note or wake (src/server/note_store.cpp
// 88-92): a v1 that never had one has no epoch, and nothing of its own to name it by. Its id is then a random version
// 4 GUID, minted for this import, which the kind that mints it reports as a notice (the receipt holds it): never one
// id shared by every such v1, and never the empty epoch's.
std::string mint_v1_server_id();

// The id of the nexus AI's message a prompt gives, by its own header, its first line (v1.0.80 src/sync/bus_peer.h
// busHeaderId); empty for any other prompt.
std::string v1_native_id(std::string_view prompt);

// Where a transcript begins as v1's server holds it: after the last /clear, whose mark is an entry of kind 4 ("Context
// cleared.", src/server/durable.cpp kContextBoundary, DurableStore::held). What is before it stays in v1's store and is never
// shown, given or held again.
inline constexpr std::uint8_t kV1ContextBoundary = 4;
std::size_t v1_context_start(const std::vector<V1Entry>& entries) noexcept;

// v1's receipt counter for `key` (src/store/store.h applied): 0 when there is none.
std::uint64_t v1_applied(const V1StoreState& store, const std::string& key);

// The v2 store under <to>/store, for every kind that writes records (row 5.3): made by the first kind that opens it,
// and opened as it is by each after (the sink makes every directory new, so a second make of it would be refused).
[[nodiscard]] Status open_v2_store(ImportSink& v2, std::string_view kind, std::unique_ptr<store::Store>& out);

// The bus's own name for a v1 instance: v1 writes none for the AI's default instance, v2 says "local".
std::string v2_instance(std::string_view v1_instance);

}  // namespace nexus::app::migration
