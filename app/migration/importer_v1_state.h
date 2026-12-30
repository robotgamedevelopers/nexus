// What several import kinds read of v1 (row 5.3): the session store, the notes file and the roster, read through
// V1Source and checked, and the id the import gives v1's server. importer.h is the contract; this is shared reading.
#pragma once

#include "importer.h"
#include "v1_types.h"

#include "../drivers/ended_work.h"
#include "../store/store.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

// Whether the AI said it is off duty (v1.0.80 src/sync/ledger.h, its last word).
bool v1_off_duty(const V1StoreState& store, const std::string& ai);

// Whether the roster v1 has no longer names the AI: v1's hub then takes it for one that left (src/server/drivers.cpp
// startSession, `gone`).
bool v1_ai_gone(const V1Registry& roster, bool present, const std::string& ai);

// The other AIs' messages written into the turn of session `id` that is open, each by its id and its prompt: v1's next start
// gives them to the AI again (Hub::cutTurnMail), or back to their senders when the AI is gone (Hub::returnCutMail).
std::vector<std::pair<std::string, std::string>> v1_cut_mail(const V1StoreState& store, std::uint64_t id, const V1Session& s);

// The prompts waiting for the driver of session `id` as v1's next start finds them (importer_sessions.cpp).
// `places`: where each stood in driver.waiting (kNotWaiting: put before them).
inline constexpr std::size_t kNotWaiting = static_cast<std::size_t>(-1);
std::vector<std::string> v1_waiting_prompts(const V1StoreState& store, std::uint64_t id, const V1Session& s, bool gone,
                                            std::vector<std::size_t>* places = nullptr);

// Of those, the other AIs' messages of an AI that is off duty: v1 gives it none until it is back (src/server/supervisor.cpp:
// the oldest prompt that is no message goes before them), and v2's driver gives what waits for it in order. So they are not
// its driver's in v2: they go with the mail v1 holds (kV1GatedMailKind), which the bus keeps for it. By the message's entry
// in the transcript: the prompt to give. Empty for an AI that is not off duty (importer_bus_messages.cpp).
std::map<std::size_t, std::string> v1_mail_off_duty(const V1StoreState& store, std::uint64_t id, const V1Session& s, bool gone);

// The notice of ended work v1 owes a session, as its next start would send it; empty when it owes none
// (importer_ended_work.cpp). And its record while the gate holds it back (kV1GatedEndedWorkKind).
drivers::EndedWorkNotice v1_ended_work(const V1DriverState& driver);
store::Bytes encode_ended_work(const drivers::EndedWorkNotice& notice);
[[nodiscard]] bool decode_ended_work(store::ByteSpan raw, drivers::EndedWorkNotice& out);

// The id of the nexus AI's message a prompt gives, by its own header, its first line (v1.0.80 src/sync/bus_peer.h
// busHeaderId); empty for any other prompt.
std::string v1_native_id(std::string_view prompt);

// Where a transcript begins as v1's server holds it: after the last /clear, whose mark is an entry of kind 4 ("Context
// cleared.", src/server/durable.cpp kContextBoundary, DurableStore::held). What is before it stays in v1's store and is never
// shown, given or held again.
inline constexpr std::uint8_t kV1ContextBoundary = 4;
std::size_t v1_context_start(const std::vector<V1Entry>& entries) noexcept;

// A session as a notice names it to the person: its number, its AI, and its name when it has one.
std::string v1_tab(std::uint64_t id, const V1SessionInfo& info);

// How the notices of what is left out on purpose begin, behind their number or their tab: the acceptance counter counts them by these
// (app/tests/engine_import_accept.cpp left_out).
inline constexpr const char* kOfNoAi = " names no AI";
inline constexpr const char* kLeftCleared = " from before the last /clear of ";
inline constexpr const char* kLeftClearedMail = " a /clear put behind it before it was given";
inline constexpr const char* kLeftSettings = ": its model and effort are not set";
inline constexpr const char* kGoalNotCarried = "This session's goal was not carried on: its conversation did not go on. Type /goal with it to set it again:\n\xe2\x80\xa2 ";
inline constexpr const char* kLeftGoal = ": its goal was held by a conversation that does not go on";
inline constexpr const char* kLeftUnsent = ": it was closed for good with unsent prompts";
inline constexpr const char* kLeftCut = ": an entry comes with its beginning only";

// The server id in a v2 store's bus registry; empty when it has no registry.
[[nodiscard]] Status v2_server_of(const store::Store& st, std::string& out);

// v1's receipt counter for `key` (src/store/store.h applied): 0 when there is none.
std::uint64_t v1_applied(const V1StoreState& store, const std::string& key);

// The v2 store under <to>/store, for every kind that writes records (row 5.3): made by the first kind that opens it,
// and opened as it is by each after (the sink makes every directory new, so a second make of it would be refused).
[[nodiscard]] Status open_v2_store(ImportSink& v2, std::string_view kind, std::shared_ptr<store::Store>& out);

// Why v1 does not read `rel`, a file or directory below its root that another login could have written (its ReadOwned and
// ownerPath: this login's, with no write for its group or the others); empty when only this login can. A link is the reader's
// to refuse, and one that is missing is empty too.
[[nodiscard]] Status v1_others_can_write(const V1Source& v1, const std::string& rel, std::string& why);

// The bus's own name for a v1 instance: v1 writes none for the default instance of an AI that has none named, v2 says "local".
std::string v2_instance(std::string_view v1_instance);

}  // namespace nexus::app::migration
