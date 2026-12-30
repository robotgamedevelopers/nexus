// The sessions kind (row 5.3): v1's sessions with their transcripts and the times of their entries, into the records
// the v2 engine reads them from: one driver session record each (DriverSessionManager::kSessionKind, written with the
// manager's own encoder), and the bus's registry of AIs and sessions (bus.meta), with v1's server id carried as the
// predecessor (importer.h, importer_v1_state.h).
//
// What maps to what (v1.0.80 src/store/store.h; v2 app/drivers/sessions.h, app/bus/types.h):
//   a session's id          kept: v1's ids are the bus's ids, and the bus's next id is v1's next. v2's own
//                           server id is drawn here, as the engine would at its first open (server_guid.h); v1's sessions stay reachable
//                           as <v1 server id>.<id> through the predecessor, below v1's next id.
//   info                    the AI, the harness, the account, the model and the effort; every session is
//                           this server's ("local"), one on another of its AI's instances under that instance's name; the person's /name as the bus slug and as session_name; closed or archived as archived. The AI's
//                           continuing session (its lowest-numbered open one on the default instance, where v1's
//                           Hub::deliverBus sends its mail) keeps its account while ais.json lists it for the AI, and
//                           else takes the one ais.json gives it, with its harness: what the engine starts that AI's
//                           driver on (engine.cpp provision_primary_drivers).
//   the transcript          each entry as what it is, with its time (at_ms) and its marks (peer, answer, continues,
//                           compaction, where its detail and an account's email end): the person's (0) is a prompt that
//                           opens a turn unless the AI's words go on after it; another AI's message (5) is a Bus entry, its text as v1 showed it (the sender's
//                           line, then the message), which opens a turn unless it came into one; the AI's (1), a
//                           notice (2) and a tool line (3) are that in the turn. Any kind v1 did not know is a notice, as v1
//                           shows it (src/server/durable.cpp). What a message's AI was given of it (bus_prompt) v2
//                           keeps with the bus's record of the message (importer_bus_messages.cpp), not here.
//   v1's server id          made from v1's notes epoch; a v1 with no epoch gets a minted one, reported as a notice
//                           (importer_v1_state.h).
//   what v1 still owes      v1's open turn (its number and the continuation prompt), the prompts waiting for its
//                           driver (driver.waiting) and the person's queued prompts: never in the v2 driver's queue,
//                           where they would run while v1, still running beside v2, runs them too. Each session's are
//                           one record of importer.h kV1PendingKind (schema 1.0.1: u64 open turn, str continuation
//                           prompt, u64 n and n str waiting prompts, u64 m and m str queued prompts, u64 1 when the AI
//                           was working with no turn open), written only when there is one; the importer's gate gives
//                           them to the driver once v1 is confirmed stopped. As v1's own next start would have it:
//                           the other AIs' messages written in an open turn are first among the waiting prompts, to be
//                           given again and saying so (Hub::cutTurnMail, replayPrompt, putBack), and in no other way: the
//                           record names no bus attempts of the cut turn, which would give them twice. Then (1.1) u64 1 when the
//                           continuation is a goal's, and u64 n and n u64 places of the goal commands among the waiting prompts,
//                           and among the queued ones: v2 sends those as v1 does, as they are and alone
//                           (SessionSnapshot::QueuedPrompt::command). A closed or archived session is owed nothing
//                           (Hub::loadSession: such prompts are not sent); how many it had is a notice.
//                           The messages among them of an AI off duty go with its held mail (importer_bus_messages.cpp).
//   the person's stop       an AI v1's store has stopped ("nexus:stopped:<ai>", v1 Hub::stopped: an odd count) is stopped
//                           in v2 too, on the bus and in each of its sessions: nothing but the person's prompt opens a
//                           turn of it, whatever the gate later gives it. v1's store does not say since when.
//   before a /clear         not carried: v1 keeps it and shows it no more (importer_v1_state.h v1_context_start). A held
//                           message there is held no more either.
//   a very long session     whole: each entry is a record of its own (app/drivers/session_record.h). What cannot be kept, an
//                           entry, everything else of a session, or what v1 owes one, over what one record holds, is
//                           refused by the session's number and the size, before --to is made.
//   the harness's own       v1's vendor session id, when v1's own next start would resume it and its files came
//   conversation            with this import (importer_homes.h), with the directory v2 runs it in; else the session starts
//                           afresh and its first prompt carries a summary, as v1 owes it (supervisor.cpp:2183-2212).
//   a goal                  of an open session, with when nexus gives it again (app/drivers/goal_command.cpp). One its harness
//                           holds goes with that conversation: where it starts afresh, a notice asks for the goal again.
//   not carried here        the harness's name and the prompt's, and when it was archived:
//                           importer_session_facts.cpp. Ended work: importer_ended_work.cpp.
#include "importer.h"
#include "importer_gate.h"
#include "importer_homes.h"
#include "importer_v1_state.h"

#include "../bus/muted.h"
#include "../bus/presence.h"
#include "../bus/types.h"
#include "../drivers/rooms.h"
#include "../drivers/session_record.h"
#include "../drivers/sessions.h"
#include "../engine/import_hold.h"
#include "../engine/server_guid.h"
#include "../jobs/jobs.h"
#include "../store/schema.h"
#include "../sync/prompt_outbox.h"
#include "../sync/session_called.h"
#include "../store/store.h"

#include "v1_parsers.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <numeric>
#include <set>
#include <utility>

namespace nexus::app::migration {

namespace {

namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace sync = nexus::app::sync;

constexpr std::string_view kKind = "sessions";
const store::SchemaVersion kPendingSchema{1, 2, 1};

using Item = drivers::SessionSnapshot::TranscriptItem;

// Whether the message, or the person's words, at `i` were taken into the turn that ran: the AI's next words go on the block they
// cut, or a message's are no peer talk though it came in the person's turn (v1 src/sync/sessions.h SessionEntry continues, peer).
bool came_into_turn(const std::vector<V1Entry>& entries, std::size_t i, bool persons_turn) {
    if (entries[i].kind == 5 && persons_turn && !entries[i].peer) return true;
    for (std::size_t n = i + 1; n < entries.size(); ++n) {
        if (entries[n].kind == 1) return entries[n].continues;
    }
    return false;
}

// v1's transcript as the v2 driver keeps one, since the last /clear, with each entry's time; `turns` is the last turn it
// opened.
std::vector<Item> transcript_of(const std::vector<V1Entry>& entries, std::uint64_t& turns) {
    std::vector<Item> out;
    out.reserve(entries.size());
    turns = 0;
    bool persons_turn = false;
    for (std::size_t i = v1_context_start(entries); i < entries.size(); ++i) {
        const V1Entry& e = entries[i];
        Item it;
        it.text = e.text;
        it.peer = e.peer;
        it.at_ms = e.at_ms;
        it.answer = e.answer;
        it.continues = e.continues;
        it.compaction = e.compaction;
        // A mark past the text's end marks nothing (v1 src/server/durable.cpp).
        if (e.detail_start <= it.text.size()) it.detail_start = e.detail_start;
        if (e.account_email_end <= it.text.size()) it.account_email_end = e.account_email_end;
        switch (e.kind) {
            case 0:
                it.kind = Item::Kind::UserPrompt;
                it.peer = false;
                if (turns == 0 || !came_into_turn(entries, i, persons_turn)) ++turns;
                it.turn = turns;
                persons_turn = true;
                break;
            case 5:
                it.kind = Item::Kind::Bus;
                it.source = bus::envelope_id(e.bus_prompt);
                if (turns == 0 || !came_into_turn(entries, i, persons_turn)) {
                    ++turns;
                    persons_turn = false;
                }
                it.turn = turns;
                break;
            case 1:
                it.kind = Item::Kind::AiText;
                it.block_known = !e.continues;
                it.turn = turns;
                break;
            case 3:
                it.kind = Item::Kind::Tool;
                it.turn = turns;
                break;
            default:
                it.kind = Item::Kind::Notice;
                it.turn = turns;
                break;
        }
        out.push_back(std::move(it));
    }
    return out;
}

// Where a session's record names v2's server, until write() has its id: as long as one.
constexpr char kNoServer[] = "00000000-0000-4000-8000-000000000000";

// The most a session may be without its transcript, and what waits for it: v2 adds to it as it runs (a turn a restart cut, what
// is owed for it), and one it then cannot store again is one it cannot open. The room is far more than it ever adds.
constexpr std::size_t kMostHead = store::kMaxValueBytes - (std::size_t{1} << 20);

// An entry longer than this is more than v2's store holds in one record once it is escaped, and no person's or AI's words: its
// beginning is kept (app/tests/engine_import_accept.py counts by the same rule).
constexpr std::size_t kCutAt = std::size_t{32} << 20;
std::string cut_entry(const std::string& text) {
    std::size_t at = std::size_t{1} << 20;
    while (at != 0 && (static_cast<unsigned char>(text[at]) & 0xc0u) == 0x80u) --at;
    return text.substr(0, at) + "\n[nexus: the rest of this entry is in v1's store only: it was " + std::to_string(text.size()) + " bytes]";
}

// v1 Hub::conversationStart (v1.0.80 src/sync/hub.cpp): when the person last cleared session `id`, kept as the marks
// nexus:fresh:<id>:<ms>. In v2's terms (SessionSnapshot::declared_before): past the last number its AI's declarations had then.
std::uint64_t v1_declared_before(const V1StoreState& store, std::uint64_t id, const std::string& ai) {
    const std::string mark = "nexus:fresh:" + std::to_string(id) + ":";
    std::uint64_t start = 0;
    for (auto it = store.raw_applied.lower_bound(mark); it != store.raw_applied.end() && it->first.compare(0, mark.size(), mark) == 0; ++it) {
        std::uint64_t ms = 0;
        const char* const end = it->first.data() + it->first.size();
        const auto read = std::from_chars(it->first.data() + mark.size(), end, ms);
        if (it->second != 0 && read.ec == std::errc{} && read.ptr == end) start = std::max(start, ms);
    }
    std::uint64_t before = 0;
    for (const V1Ownership& own : store.ownerships) {
        jobs::OwnedEntry e;
        e.id = own.id;
        if (own.ai_name == ai && own.since_ms < start) before = std::max(before, e.number() + 1);
    }
    return before;
}

class SessionsKind final : public ImportKind {
public:
    std::string_view name() const noexcept override { return kKind; }

    Status read(V1Source& v1) override {
        snaps_.clear();  // a run may read v1 again (a v1 still running): each read starts over
        pending_.clear();
        bs_ = bus::BusState{};
        sessions_ = 0;
        epoch_.clear();
        read_notices_.clear();
        if (const Status st = read_v1_session_store(v1, kKind, store_); !st.ok()) return st;
        if (!store_.present) return Status::Ok();
        if (store_.log_held_by_snapshot) {
            read_notices_.push_back("v1's store/log is damaged inside what its store/snapshot holds: taken from the snapshot, as v1 does. "
                                    "Nothing is lost");
        } else if (store_.cut_tail_bytes != 0) {
            read_notices_.push_back("v1's store/log ends in " + std::to_string(store_.cut_tail_bytes) +
                                    " bytes that are no whole record, as after a crash: they are left out, as v1 does");
        }
        V1NotesState notes;
        if (const Status st = read_v1_notes(v1, kKind, notes); !st.ok()) return st;
        epoch_ = notes.epoch;
        if (const Status st = read_v1_roster(v1, kKind, roster_, has_roster_); !st.ok()) return st;
        for (const auto& [id, all] : store_.of_no_ai) {
            // Everything it has, for the comparison counts it all (app/tests/engine_import_accept.cpp no_ai).
            std::string has = std::to_string(all.entries) + (all.entries == 1 ? " entry" : " entries");
            const auto also = [&](std::size_t n, const std::string& one) {
                if (n != 0) has += ", " + std::to_string(n) + " " + one + (n == 1 ? "" : "s");
            };
            also(all.prompts, "unsent prompt");
            also(all.messages, "message");
            also(all.open_turn, "open turn");
            also(all.goal, "goal");
            also(all.ended_work, "notice");
            read_notices_.push_back(kCameWithout + std::string("session ") + std::to_string(id) + kOfNoAi + ", so no AI can show it: all it has stays in v1: " + has +
                                    (all.messages != 0 ? " (messages it was not given)" : "") + (all.ended_work ? " (the notice is of ended work)" : ""));
        }
        for (auto it = store_.sessions.begin(); it != store_.sessions.end();) {
            V1Session& s = it->second;
            const std::string who = "session " + std::to_string(it->first);
            if (!drivers::parse_harness(s.info.harness)) {
                // Its words come over, to be read; there is no program to go on with it.
                read_notices_.push_back(kCameWithout + who + " of " + s.info.ai_name + " ran on \"" + s.info.harness +
                                        "\", which v2 has no program for: it is archived, with all that was said");
                if (!s.info.closed && !s.info.archived) s.info.archived = true;
            }
            ++it;
        }
        if (store_.sessions.empty()) return Status::Ok();
        if (const Status st = plan_vendor_homes(v1, store_, has_roster_ ? &roster_ : nullptr, homes_); !st.ok()) return st;
        std::size_t cleared = 0, tabs = 0;
        std::string which;
        for (auto& [id, s] : store_.sessions) {
            const std::size_t shown = v1_context_start(s.transcript);
            // v1's server drops them as it opens its store, and has nothing left that shows them (v1.0.80 src/server/durable.cpp:94).
            const auto before = static_cast<std::size_t>(std::count_if(s.transcript.begin(), s.transcript.begin() + static_cast<std::ptrdiff_t>(shown),
                                                                       [](const V1Entry& e) { return e.kind != kV1ContextBoundary; }));
            if (before != 0) {
                cleared += before;
                ++tabs;
                which += (which.empty() ? "" : ", ") + v1_tab(id, s.info) + " " + std::to_string(before);
            }
            for (std::size_t i = shown; i < s.transcript.size(); ++i) {
                std::string& text = s.transcript[i].text;
                if (text.size() <= kCutAt) continue;
                read_notices_.push_back(kCameWithout + v1_tab(id, s.info) + kLeftCut + ": number " + std::to_string(i + 1 - shown) + ", of " +
                                        std::to_string(text.size()) + " bytes. All of it stays in v1's store");
                text = cut_entry(text);
            }
        }
        if (cleared != 0) {
            read_notices_.push_back(kCameWithout + std::to_string(cleared) + (cleared == 1 ? " entry" : " entries") + kLeftCleared + std::to_string(tabs) +
                                    (tabs == 1 ? " tab" : " tabs") + ": v1 shows them no more, and they stay in its store, " + v1.root() + "/store: " + which);
        }
        // Built here, before --to is touched, so that a session v2's store cannot hold refuses with nothing written.
        build();
        v1.goals_unset().clear();
        for (const auto& [id, goal] : goals_unset_) {
            const bool shown = std::any_of(bs_.continuing_sessions.begin(), bs_.continuing_sessions.end(), [&, id = id](const auto& c) { return c.second == id; });
            const V1SessionInfo& info = store_.sessions.at(id).info;
            v1.goals_unset()[id] = {goal, v1_tab(id, info), shown ? info.ai_name : std::string(), false};
        }
        for (const auto& snap : snaps_) {
            const std::string who = "import: sessions: v1 session " + snap.config.session_id + " of " + snap.config.ai_name;
            const std::string most = " bytes, over the " + std::to_string(store::kMaxValueBytes) + " v2's store holds in one record";
            if (const std::size_t n = drivers::encode_session_head(snap).size(); n > kMostHead) {
                return Status::Refused(who + " is " + std::to_string(n) + " bytes, over the " + std::to_string(kMostHead) + " a session that is to go on may have");
            }
            for (std::size_t i = 0; i < snap.transcript.size(); ++i) {
                // An escaped byte is at most six: the entry is encoded only when it could be too long.
                if (snap.transcript[i].text.size() < store::kMaxValueBytes / 8) continue;
                if (const std::size_t n = drivers::encode_transcript_item(snap.transcript[i]).size(); n > store::kMaxValueBytes) {
                    return Status::Refused(who + ": its entry " + std::to_string(i + 1) + " is " + std::to_string(n) + most);
                }
            }
        }
        // What v1 owes goes into the session's record at the release (importer_gate.cpp), and is longer there than in the
        // record it waits in: measured as it will be, so that no import is made that can never be released.
        for (auto& snap : snaps_) {
            const auto owed = std::find_if(pending_.begin(), pending_.end(),
                                           [&](const auto& p) { return p.first == snap.config.session_id; });
            if (owed == pending_.end()) continue;
            const std::uint64_t id = std::stoull(snap.config.session_id);
            const V1Session& s = store_.sessions.at(id);
            const auto add = [&](std::string text) {
                snap.queue.push_back(drivers::SessionSnapshot::QueuedPrompt{std::move(text), false, false, false});
            };
            add(std::string(kV1InterruptedPrompt));
            add(std::string(kV1ContinueNote) + s.driver.continuation_prompt);
            for (std::string& p : v1_waiting_prompts(store_, id, s, v1_ai_gone(roster_, has_roster_, s.info.ai_name))) add(std::move(p));
            for (const std::string& p : s.queue) add(p);
            const std::size_t n = drivers::encode_session_head(snap).size();
            snap.queue.clear();
            if (n > kMostHead) {
                return Status::Refused("import: sessions: v1 session " + snap.config.session_id + " of " +
                                       snap.config.ai_name + " with its waiting prompts is " + std::to_string(n) +
                                       " bytes, over the " + std::to_string(kMostHead) +
                                       " a session that is to go on may have");
            }
        }
        sessions_ = store_.sessions.size();
        store_ = V1StoreState{};
        return Status::Ok();
    }

    Status write(V1Source& v1, ImportSink& v2) override {
        // Checksum: SHA-256 over "<kind>\n<key>\n<length>\n<bytes>" for each record written, in the order written
        // (the driver session records by id, the person's session_name, what v1 still owes by id, then bus.meta),
        // as they are without v2's server id (importer.h KindTally). Count: the sessions.
        std::string summed;
        tally_ = KindTally{};
        notices_ = read_notices_;
        for (const auto& [id, unset] : v1.goals_unset()) {
            if (!unset.in_prompt) {
                const auto snap = std::find_if(snaps_.begin(), snaps_.end(), [&, id = id](const auto& s) { return s.config.session_id == std::to_string(id); });
                Item said;
                said.kind = Item::Kind::Notice;
                said.at_ms = snap->transcript.empty() ? 0 : snap->transcript.back().at_ms;
                said.text = std::string(kGoalNotCarried) + unset.goal;
                snap->transcript.push_back(std::move(said));
            }
            notices_.push_back(kCameWithout + unset.named + kLeftGoal +
                               (unset.in_prompt ? ": its words stand in the tab's prompt, not sent; Enter sets it again"
                                                : ": its words are the last line of the conversation; to set it again, type /goal with them"));
        }
        if (sessions_ == 0) {
            tally_.sha256 = sha256_hex_str(summed);
            return Status::Ok();
        }
        std::string v1_id;
        if (!epoch_.empty()) {
            v1_id = v1_server_id(epoch_);
        } else {
            v1_id = mint_v1_server_id();
            notices_.push_back("v1 has no notes epoch (it writes one only with its first note or wake), so its server "
                               "id was minted for this import: " + v1_id);
        }
        bs_.predecessors.assign(1, bus::PredecessorServer{v1_id, bs_.next_session_id});
        // The id v2's server is to have, which the engine would else mint at its first open and stamp every session's record
        // with, a commit each (engine.cpp resolve_server_guid, DriverSessionManager::recover_from_store). The checksum is
        // over what comes of v1 alone, so that two imports of one v1 agree (importer.h KindTally).
        const std::string meta = bus::encode_meta(bs_);
        std::string guid;
        if (const auto minted = engine::generate_server_guid(guid); !minted.ok()) {
            return Status::IoError("import: sessions: no id for v2's server: " + minted.what);
        }
        bs_.server_guid = guid;
        const std::string stamped_meta = bus::encode_meta(bs_);
        std::shared_ptr<store::Store> st;
        if (const Status os = open_v2_store(v2, kKind, st); !os.ok()) return os;
        // Kept as v2's own server keeps them, by its writer; a very long one in transactions of its own, which the import's
        // marker covers. The checksum is over each session whole, whatever records it is kept in.
        std::vector<const drivers::SessionSnapshot*> all;
        for (drivers::SessionSnapshot& snap : snaps_) {
            const store::Bytes bytes = drivers::encode_session_record(snap);
            summed += std::string(drivers::DriverSessionManager::kSessionKind) + "\n" + snap.config.session_id + "\n" +
                      std::to_string(bytes.size()) + "\n" + std::string(bytes.begin(), bytes.end());
            snap.global_id = guid + "." + snap.config.session_id;  // v2 sets aside a session that names another server
            all.push_back(&snap);
        }
        // The person's /name (v1 SessionInfo::name, the bus slug). Empty after the same keep as /name writes nothing.
        // An import already made is left as it is.
        std::vector<std::pair<std::string, store::Bytes>> person_names;
        for (const auto& sep : bs_.sessions) {
            const std::string kept = sync::kept_session_name(sep.slug);
            if (kept.empty()) continue;
            person_names.emplace_back(std::to_string(sep.id), store::Bytes(kept.begin(), kept.end()));
        }
        const auto committed = drivers::SessionRecords(*st).commit(all, [&](store::Transaction& tx) {
            for (const auto& [key, bytes] : person_names) {
                if (auto s = tx.put(sync::kKindSessionName, key, bytes); !s.is_ok()) return s;
            }
            for (auto& [key, bytes] : pending_) {
                if (auto s = tx.put(kV1PendingKind, key, bytes, kPendingSchema); !s.is_ok()) return s;
            }
            for (const auto& [ai, kinds] : muted_) {
                if (auto s = tx.put(bus::kMutedKind, ai, store::Bytes(kinds.begin(), kinds.end())); !s.is_ok()) return s;
            }
            // No AI starts before the person says so (app/engine/import_hold.h).
            if (auto s = tx.put(engine::kImportHoldKind, engine::kImportHoldKey, store::Bytes{'1'}); !s.is_ok()) return s;
            return tx.put("bus.meta", "state", store::Bytes(stamped_meta.begin(), stamped_meta.end()));
        });
        if (!committed.is_ok()) return Status::IoError("import: sessions: " + committed.message());
        for (const auto& [key, bytes] : person_names) {
            summed += std::string(sync::kKindSessionName) + "\n" + key + "\n" +
                      std::to_string(bytes.size()) + "\n" + std::string(bytes.begin(), bytes.end());
        }
        for (const auto& [key, bytes] : pending_) {
            summed += std::string(kV1PendingKind) + "\n" + key + "\n" + std::to_string(bytes.size()) + "\n" +
                      std::string(bytes.begin(), bytes.end());
        }
        for (const auto& [ai, kinds] : muted_) summed += std::string(bus::kMutedKind) + "\n" + ai + "\n" + std::to_string(kinds.size()) + "\n" + kinds;
        summed += "bus.meta\nstate\n" + std::to_string(meta.size()) + "\n" + meta;
        tally_.count = sessions_;
        tally_.sha256 = sha256_hex_str(summed);
        return Status::Ok();
    }

    KindTally tally() const override { return tally_; }
    std::vector<std::string> notices() const override { return notices_; }

private:
    // What write() puts, from what read() read: the records, what v1 still owes, and the registry.
    void build() {
        auto& pending = pending_;
        bus::BusState& bs = bs_;
        std::map<std::string, std::uint64_t> uid_of;
        std::uint64_t last_id = 0;
        goals_unset_.clear();
        std::map<HomeResume, std::vector<std::uint64_t>> afresh;
        for (const auto& [id, s] : store_.sessions) {
            last_id = std::max(last_id, id);
            if (uid_of.count(s.info.ai_name) == 0) {
                bus::AiEndpoint ep;
                ep.ai_uid = bs.next_ai_uid++;
                ep.name = s.info.ai_name;
                if (has_roster_) {
                    const std::string& ai = s.info.ai_name;  // a lambda captures no structured binding (C++17)
                    ep.removed = std::none_of(roster_.ais.begin(), roster_.ais.end(),
                                              [&ai](const V1Ai& a) { return a.name == ai; });
                }
                uid_of[s.info.ai_name] = ep.ai_uid;
                if (stopped(s.info.ai_name)) bs.stopped[bus::ascii_lower(s.info.ai_name)] = 0;
                read_muted(s.info.ai_name);
                bs.ais.push_back(std::move(ep));
            }
            const std::uint64_t uid = uid_of[s.info.ai_name];
            bus::SessionEndpoint sep;
            sep.id = id;
            sep.ai_uid = uid;
            sep.ai_name = s.info.ai_name;
            // Every session is this server's ("local"); one on another of its AI's instances keeps its name, and
            // the engine gives it that instance's directory (provision_primary_drivers).
            const V1Instance* elsewhere = other_instance(has_roster_ ? &roster_ : nullptr, s.info);
            sep.instance = has_roster_ ? std::string("local") : v2_instance(s.info.instance);
            sep.slug = s.info.name;
            sep.archived = s.info.closed || s.info.archived;
            sep.authoritative_acceptance = true;
            const auto context = s.transcript.begin() + static_cast<std::ptrdiff_t>(v1_context_start(s.transcript));
            sep.has_replied = std::any_of(context, s.transcript.end(),
                                          [](const V1Entry& e) { return e.kind == 1u; });
            const bool continuing = !sep.archived && sep.instance == "local" && elsewhere == nullptr &&
                                    bs.continuing_sessions.count(uid) == 0;
            if (continuing) bs.continuing_sessions[uid] = id;
            bs.sessions.push_back(std::move(sep));

            drivers::SessionSnapshot snap;
            snap.config.session_id = std::to_string(id);
            snap.global_id = std::string(kNoServer) + "." + snap.config.session_id;  // write() puts the id in
            snap.config.ai_name = s.info.ai_name;
            snap.config.harness = drivers::parse_harness(s.info.harness).value_or(drivers::Harness::Mock);  // none of v2's: archived
            snap.config.account = s.info.account;
            snap.account_pinned = !s.info.auto_account;     // at its limit it stays where the person put it
            snap.config.model = s.info.model;
            snap.config.effort = s.info.effort;
            if (elsewhere != nullptr) snap.config.instance = elsewhere->name;
            const SessionAccount on = session_account(has_roster_ ? &roster_ : nullptr, s.info, continuing);
            snap.config.account = on.account;
            const auto before_harness = snap.config.harness;
            if (const auto harness = drivers::parse_harness(on.provider)) snap.config.harness = *harness;
            // Going on with another harness keeps nothing of the old one's: its model and effort go with it,
            // as settle_account clears them (engine.cpp).
            if (snap.config.harness != before_harness) {
                if (!snap.config.model.empty() || !snap.config.effort.empty()) {
                    read_notices_.push_back(kCameWithout + v1_tab(id, s.info) + kLeftSettings + ": v1 had " +
                                            (snap.config.model.empty() ? "" : "the model " + snap.config.model + " ") +
                                            (snap.config.effort.empty() ? "" : "the effort " + snap.config.effort + " ") + "for " + s.info.harness +
                                            ", and its account " + on.account + " is of " + on.provider);
                }
                snap.config.model.clear();
                snap.config.effort.clear();
            }
            const HomeSession& own = homes_.sessions[id];
            if (own.resume == HomeResume::Resume) {
                snap.vendor_session_id = s.driver.session;
                // One that works in a room of its home does so wherever the session is: nothing to compare at its start.
                if (drivers::driver_working_dir(snap.config.harness, "/home", own.dir, snap.config.session_id, true) == own.dir) {
                    snap.vendor_session_dir = own.dir;
                }
                snap.summary_owed = s.driver.summary;
            } else {
                const bool dropped = own.resume != HomeResume::None && s.driver.next_turn > 1;
                snap.summary_owed = s.driver.summary || dropped;
                if (dropped) afresh[own.resume].push_back(id);
            }
            snap.stopped_by_person = stopped(s.info.ai_name);
            snap.declared_before = v1_declared_before(store_, id, s.info.ai_name);
            if (!s.info.goal.empty() && !s.info.closed && !s.info.archived) {
                if (own.resume == HomeResume::Resume || s.info.goal_next_ms != 0 || !drivers::harness_holds_goals(snap.config.harness)) {
                    snap.goal = s.info.goal;
                    snap.goal_next_ms = s.info.goal_next_ms;
                } else {
                    goals_unset_[id] = s.info.goal;
                }
            }
            std::uint64_t turns = 0;
            snap.transcript = transcript_of(s.transcript, turns);
            snap.next_turn = std::max<std::uint64_t>({1, s.driver.next_turn, turns + 1});
            snaps_.push_back(snap);
            const bool gone = v1_ai_gone(roster_, has_roster_, s.info.ai_name);
            std::vector<std::size_t> stood;     // each one's place among v1's own, which its goals are named by
            std::vector<std::string> waiting = v1_waiting_prompts(store_, id, s, gone, &stood);
            for (const auto& [entry, prompt] : v1_mail_off_duty(store_, id, s, gone)) {
                for (std::size_t i = waiting.size(); i-- > 0;) {
                    if (waiting[i] != prompt) continue;
                    waiting.erase(waiting.begin() + static_cast<std::ptrdiff_t>(i));
                    stood.erase(stood.begin() + static_cast<std::ptrdiff_t>(i));
                }
            }
            std::string continuation = s.driver.continuation_prompt;
            if (s.info.closed || s.info.archived) {
                const std::size_t unsent = s.driver.waiting.size() + s.queue.size() + (continuation.empty() ? 0 : 1);
                if (unsent != 0 && s.info.archived) {
                    // As v1 writes it when the person opens the session again (src/sync/hub.cpp loadSession): they are not sent,
                    // and their words are in the conversation. v2 opens it as it is, so they are written now.
                    drivers::SessionSnapshot::TranscriptItem said;
                    said.kind = drivers::SessionSnapshot::TranscriptItem::Kind::Notice;
                    said.at_ms = s.info.archived_ms;
                    said.text = "Not sent: these prompts were waiting when this session was archived; send again any you still want:";
                    std::vector<std::string> all = s.driver.waiting;
                    if (!continuation.empty()) all.insert(all.begin(), continuation);
                    all.insert(all.end(), s.queue.begin(), s.queue.end());
                    for (const std::string& p : all) said.text += "\n\xe2\x80\xa2 " + p;
                    snaps_.back().transcript.push_back(std::move(said));
                }
                if (unsent != 0) {
                    const std::string many = std::to_string(unsent) + " prompt" + (unsent == 1 ? "" : "s");
                    if (s.info.archived) {
                        read_notices_.push_back(v1_tab(id, s.info) + " is archived with " + many + " never sent: in the conversation, as v1 lists them "
                                                "when it is opened again");
                    } else {
                        read_notices_.push_back(kCameWithout + v1_tab(id, s.info) + kLeftUnsent + ": " + many +
                                                ". v1 never opens it again, and their words stay in v1's store");
                    }
                }
                continue;
            }
            if (s.driver.open_turn != 0 || s.driver.working || !continuation.empty() || !waiting.empty() ||
                !s.queue.empty()) {
                // Which entry shows each of the person's: two may have the same words, and the later of them is the later entry's.
                auto& said = snaps_.back().transcript;
                std::size_t end = said.size();
                const auto shows = [&](const std::string& prompt, std::string source) {
                    for (std::size_t i = end; i-- > 0;) {
                        if (said[i].kind != Item::Kind::UserPrompt || said[i].text != prompt) continue;
                        said.set_source(i, std::move(source));
                        end = i;
                        return;
                    }
                };
                for (std::size_t i = waiting.size(); i-- > 0;) shows(waiting[i], v1_waiting_source(i));
                if (!continuation.empty()) shows(continuation, std::string(kV1ContinuedSource));
                store::AdditiveRecordBuilder owed(kPendingSchema);
                owed.add_u64(s.driver.open_turn).add_str(continuation);
                owed.add_u64(waiting.size());
                for (const std::string& p : waiting) owed.add_str(p);
                owed.add_u64(s.queue.size());
                for (const std::string& p : s.queue) owed.add_str(p);
                owed.add_u64(s.driver.working ? 1 : 0);
                owed.add_u64(s.driver.goal_turn && !continuation.empty() ? 1 : 0);
                std::vector<std::uint64_t> places;
                for (std::size_t i = 0; i < waiting.size(); ++i) {
                    const auto& goals = s.driver.waiting_goals;
                    if (std::find(goals.begin(), goals.end(), stood[i]) != goals.end()) places.push_back(i);
                }
                owed.add_u64(places.size());
                for (const std::uint64_t at : places) owed.add_u64(at);
                owed.add_u64(s.driver.queued_goals.size());
                for (const std::uint64_t at : s.driver.queued_goals) owed.add_u64(at);
                // Why the continuation waits, when a limit cut it: the model's, or the accounts that refused it; and what the
                // session is on, for another account or model chosen before the release is what it waited for.
                owed.add_u64(s.driver.model_limit_pending && !continuation.empty() ? 1 : 0);
                const auto refused = continuation.empty() ? std::vector<std::string>{} : s.driver.exhausted_accounts;
                owed.add_u64(refused.size());
                for (const std::string& account : refused) owed.add_str(account);
                owed.add_str(snap.config.account).add_str(snap.config.model);
                pending.emplace_back(snap.config.session_id, owed.finish());
            }
        }
        // An AI of the roster that never had a session is known to its friends too: it is not new at v2's first start.
        for (const V1Ai& ai : roster_.ais) {
            if (uid_of.count(ai.name) != 0) continue;
            bus::AiEndpoint ep;
            ep.ai_uid = bs.next_ai_uid++;
            ep.name = ai.name;
            uid_of[ai.name] = ep.ai_uid;
            if (stopped(ai.name)) bs.stopped[bus::ascii_lower(ai.name)] = 0;
            read_muted(ai.name);
            bs.ais.push_back(std::move(ep));
        }
        bs.next_session_id = std::max(store_.next_session, last_id + 1);
        for (const auto& [why, ids] : afresh) {
            std::string line = std::to_string(ids.size()) + (ids.size() == 1 ? " session starts" : " sessions start") +
                               " afresh, given a summary with the next prompt: ";
            switch (why) {
                case HomeResume::OtherAccount: line += "the conversation belongs to another account"; break;
                case HomeResume::NoAccount: line += "v1 did not record whose the conversation is"; break;
                case HomeResume::OtherDirectory: line += "the conversation was held in another directory"; break;
                case HomeResume::NotFound: line += "the conversation's files are not in its account's home"; break;
                case HomeResume::V1Running: line += "v1 is still running"; break;
                case HomeResume::None:
                case HomeResume::Resume: break;
            }
            line += " (";
            for (std::size_t i = 0; i < ids.size() && i < 20; ++i) line += (i == 0 ? "" : ", ") + std::to_string(ids[i]);
            read_notices_.push_back(line + (ids.size() > 20 ? ", ...)" : ")"));
        }
    }

    // v1.0.80 src/sync/hub.cpp Hub::stopped.
    bool stopped(const std::string& ai) const {
        return v1_applied(store_, "nexus:stopped:" + ai) % 2 == 1;
    }

    // The friend notes the AI turned off: v1.0.80 Hub::notifyOff (an odd count per kind), with an old store's "stopped"
    // carried as Hub::carryNotifyKinds carries it (src/sync/hub.cpp:308-337).
    void read_muted(const std::string& ai) {
        if (const auto off = notify_off(ai); off != 0) muted_[bus::ascii_lower(ai)] = bus::encode_muted(off);
    }

    bus::KindsOff notify_off(const std::string& ai) const {
        bus::KindsOff off = 0;
        for (unsigned i = 0; i < static_cast<unsigned>(bus::NoteKind::Count); ++i) {
            const auto kind = static_cast<bus::NoteKind>(i);
            if (v1_applied(store_, "nexus:notify:" + ai + ":" + bus::kind_name(kind)) % 2 == 1) off |= bus::bit(kind);
        }
        const bus::KindsOff stopped_kind = bus::bit(bus::NoteKind::Stopped);
        if ((off & stopped_kind) != 0 && v1_applied(store_, "nexus:notify-carried") == 0) {
            off = (off & ~stopped_kind) | bus::bit(bus::NoteKind::TurnEnded) | bus::bit(bus::NoteKind::SessionBroke) |
                  bus::bit(bus::NoteKind::OffDuty);
        }
        return off;
    }

    V1StoreState store_;
    HomesPlan homes_;
    V1Registry roster_;
    bool has_roster_ = false;
    std::map<std::string, std::string> muted_;  // what each AI turned off (bus/muted.h)
    std::string epoch_;
    std::size_t sessions_ = 0;
    std::vector<drivers::SessionSnapshot> snaps_;
    std::vector<std::pair<std::string, store::Bytes>> pending_;
    bus::BusState bs_;
    std::vector<std::string> read_notices_, notices_;
    std::map<std::uint64_t, std::string> goals_unset_;
    KindTally tally_;
};

}  // namespace

bool v1_ai_gone(const V1Registry& roster, bool present, const std::string& ai) {
    return present && std::none_of(roster.ais.begin(), roster.ais.end(), [&ai](const V1Ai& a) { return a.name == ai; });
}

std::vector<std::pair<std::string, std::string>> v1_cut_mail(const V1StoreState& store, std::uint64_t id, const V1Session& s) {
    std::vector<std::pair<std::string, std::string>> cut;
    if (s.driver.open_turn == 0) return cut;
    for (const std::string& mail : s.driver.turn_mail) {
        const std::string returned = "nexus:mail-returned:" + mail + ":" + std::to_string(id) + ":";
        const auto back = store.raw_applied.lower_bound(returned);
        if (v1_applied(store, "nexus:mail:" + std::to_string(id) + ":" + mail) == 0 ||
            (back != store.raw_applied.end() && back->first.compare(0, returned.size(), returned) == 0)) {
            continue;
        }
        const auto context = s.transcript.begin() + static_cast<std::ptrdiff_t>(v1_context_start(s.transcript));
        const auto e = std::find_if(context, s.transcript.end(), [&mail](const V1Entry& x) {
            return x.kind == 5u && v1_native_id(x.bus_prompt) == mail;
        });
        if (e != s.transcript.end()) cut.emplace_back(mail, e->bus_prompt);
    }
    return cut;
}

// The prompts waiting for v1's driver as v1's next start finds them (src/server/drivers.cpp startSession): when a
// turn is open, the nexus AIs' messages written in it are put back first, after a prompt of the server's own.
std::vector<std::string> v1_waiting_prompts(const V1StoreState& store, std::uint64_t id, const V1Session& s, bool gone,
                                            std::vector<std::size_t>* places) {
    std::vector<std::string> waiting = s.driver.waiting;
    if (places != nullptr) {
        places->resize(waiting.size());
        std::iota(places->begin(), places->end(), std::size_t{0});
    }
    if (gone) return waiting;
    std::vector<std::string> again;
    for (const auto& [mail, prompt] : v1_cut_mail(store, id, s)) {
        std::string p = prompt + std::string(kV1ReplayNote);
        if (std::find(waiting.begin(), waiting.end(), p) == waiting.end() &&
            std::find(again.begin(), again.end(), p) == again.end()) {
            again.push_back(std::move(p));
        }
    }
    if (again.empty()) return waiting;
    const bool server_first = !waiting.empty() && (waiting.front() == kV1InterruptedPrompt ||
                                                   waiting.front() == kV1SwitchedPrompt);
    waiting.insert(waiting.begin() + (server_first ? 1 : 0), again.begin(), again.end());
    if (places != nullptr) places->insert(places->begin() + (server_first ? 1 : 0), again.size(), kNotWaiting);
    return waiting;
}

std::unique_ptr<ImportKind> make_sessions_kind() { return std::make_unique<SessionsKind>(); }

}  // namespace nexus::app::migration
