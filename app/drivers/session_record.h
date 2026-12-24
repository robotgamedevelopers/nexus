// How a driver session is kept in the store. Its transcript is a log, so that a change costs what changed and not the
// whole conversation: 60 MB of it were 180 MB written and near a second of the engine's loop, for every line.
//
//   driver_session          / "<sid>"                     everything but the transcript, as JSON (sessions.cpp)
//   driver_transcript       / "<sid>"                     the log's generation and how many entries it has
//   driver_transcript_entry / "<sid>/<generation>/<n>"    one entry each, JSON, 1..count; both numbers 16 hex digits
//
// A change goes in one transaction: the entries that are new or differ, the ones past a shorter end erased, the count,
// and the session. An entry past the count, or of another generation, is nobody's and is never read.
//
// A transcript the store does not hold yet (a store of an older build, an import, a fresh conversation under the same
// id) is written into the next generation, a long one in pieces of its own, and the last piece's transaction names that
// generation: a server that dies on the way finds the one before, whole. What is then nobody's is erased after, and at
// the next open.
//
// Format: the session's record had the transcript in it ("transcript"). This build reads both, and moves an old one over
// when it opens the store. The change is additive, as the store's guard asks (app/store/schema.h): an older build that
// opens a moved store after a rollback runs the session on with an empty transcript, and writes "transcript" with its
// own entries. That word beside a log says so, and the next open puts them behind the log's.
// Model: models/AppSessionRecord.tla.
#pragma once

#include "../store/store.h"
#include "status.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace nexus::app::drivers {

struct SessionSnapshot;

inline constexpr const char* kTranscriptLogKind = "driver_transcript";
inline constexpr const char* kTranscriptEntryKind = "driver_transcript_entry";

class SessionRecords {
public:
    using Extra = std::function<Status(store::Transaction&)>;
    static constexpr std::size_t kPieceBytes = 4u * 1024u * 1024u;

    // `piece_bytes`: how much of a transcript written whole goes in one transaction.
    explicit SessionRecords(store::Store& store, std::size_t piece_bytes = kPieceBytes)
        : store_(store), piece_bytes_(piece_bytes) {}

    // The session a `driver_session` record is of, with its transcript. Not ok: the record, or its log, is corrupt.
    // `move_over`: the record still has a transcript in it, so it is to be committed once.
    [[nodiscard]] Status load(const store::Record& record, SessionSnapshot& out, bool& move_over);
    // Keeps the session, or all of them, and what `extra` puts, in one transaction. Not ok: nothing was kept.
    [[nodiscard]] Status commit(const SessionSnapshot& snap, const Extra& extra = {});
    [[nodiscard]] Status commit(const std::vector<const SessionSnapshot*>& snaps, const Extra& extra = {});
    // Erases the entries that are nobody's. `kept`: ids whose logs stay although they have no session (a corrupt
    // session's, set aside).
    [[nodiscard]] Status sweep(const std::function<bool(const std::string&)>& kept = {});

private:
    struct Log {
        std::uint64_t generation = 0;
        std::uint64_t count = 0;
        std::uint64_t write = 0;    // the write that made it so, as TranscriptList::stored_as names it; 0: by none of ours
    };
    struct Plan {
        const SessionSnapshot* snap = nullptr;
        Log now;                    // what the store has
        std::uint64_t generation = 0;
        std::size_t from = 0;       // the entries before this are in it
        bool whole = false;
    };
    [[nodiscard]] Status read_log(const std::string& sid, Log& out) const;
    [[nodiscard]] Status plan(const SessionSnapshot& snap, Plan& out);
    [[nodiscard]] Status stage(store::Transaction& tx, const Plan& plan) const;
    [[nodiscard]] Status erase_all(const std::vector<std::string>& keys);

    store::Store& store_;
    std::size_t piece_bytes_;
    std::map<std::string, Log> logs_;
    std::uint64_t writes_ = 0;
};

// The session as one record with its transcript in it (encode_session_record), for a reader that wants the whole: tests and
// tools. nullopt: there is none, or it is corrupt.
[[nodiscard]] std::optional<store::Record> whole_session_record(store::Store& store, const std::string& session_id);

// One session in one transaction, whatever its size: for a writer that is no engine and has the store to itself (the
// importer's gate). `session` is as SessionRecords::load gave it.
[[nodiscard]] Status put_session_whole(store::Transaction& tx, const SessionSnapshot& session);

}  // namespace nexus::app::drivers
