// How a driver session is kept in the store. Its transcript is a log, so that a change costs what changed and not the
// whole conversation: 60 MB of it were 180 MB written and near a second of the engine's loop, for every line.
//
//   driver_session          / "<sid>"                     everything but the transcript, as JSON (sessions.cpp)
//   driver_transcript       / "<sid>"                     the log's generation and how many entries it has
//   driver_transcript_entry / "<sid>/<generation>/<n>"    one entry each, JSON, 1..count; both numbers 16 hex digits
//   driver_transcript_aside / "<quarantined key>"         the log record of a session set aside as corrupt, as it was: its
//                                                         entries stay, whatever becomes of the id
//
// A change goes in one transaction: the entries that are new or differ, the ones past a shorter end erased, the count,
// and the session. When those entries, of all the sessions kept together, are more than a piece (kPieceBytes), the store
// may not take them in one: the session is then written whole, as below. An entry past the count, or of another generation, is nobody's and is never read.
//
// A transcript the store does not hold yet (a store of an older build, an import, a fresh conversation under the same
// id) is written into a generation no entry was ever in, a very long one in pieces of its own, and the last piece's
// transaction names that generation: a server that dies on the way finds the one before, whole. What is then nobody's is erased after, and at
// the next open.
//
// Format: the session's record had the transcript in it ("transcript"). This build reads both, and moves an old one over
// when it opens the store. The change is additive, as the store's guard asks (app/store/schema.h): an older build that
// opens a moved store after a rollback runs the session on with an empty transcript, and writes "transcript" with its
// own entries. That word beside a log says so, and the next open puts them behind the log's. What that cannot tell: a
// conversation the person cleared under the older build, or a session it made anew under a corrupt one's id, has the old
// entries in front of it again when this one is back.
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
inline constexpr const char* kTranscriptAsideKind = "driver_transcript_aside";

class SessionRecords {
public:
    using Extra = std::function<Status(store::Transaction&)>;
    // Far over the store's own compaction limit (4 MiB of journal), which writes the whole store: one piece costs one.
    static constexpr std::size_t kPieceBytes = 64u * 1024u * 1024u;

    // `piece_bytes`: how much of the transcripts goes in one transaction. `now_ms`: the clock a commit gives the entries it
    // stores first their time by, while it is not 0; with none they keep what they have.
    explicit SessionRecords(store::Store& store, std::size_t piece_bytes = kPieceBytes, const std::uint64_t* now_ms = nullptr)
        : store_(store), piece_bytes_(piece_bytes), now_ms_(now_ms) { look(); }

    // The session a `driver_session` record is of, with its transcript. Not ok: the record, or its log, is corrupt.
    // `move_over`: the record still has a transcript in it, so it is to be committed once.
    [[nodiscard]] Status load(const store::Record& record, SessionSnapshot& out, bool& move_over);
    // Keeps the session, or all of them, and what `extra` puts, in one transaction, with no more than a piece of their
    // transcripts in it: the rest is written before, where nobody reads it until then. Not ok: nothing was kept.
    [[nodiscard]] Status commit(const SessionSnapshot& snap, const Extra& extra = {});
    [[nodiscard]] Status commit(const std::vector<const SessionSnapshot*>& snaps, const Extra& extra = {});
    // In the transaction that sets a corrupt session aside as `quarantined_key`: its log goes with it, unread, and a
    // session made anew under the id starts one of its own.
    [[nodiscard]] Status set_aside(store::Transaction& tx, const std::string& sid, const std::string& quarantined_key);
    // Before any session is made or loaded: a log with no session was a corrupt one's that an older build set aside, for
    // it knew nothing of logs. It is set aside too.
    [[nodiscard]] Status set_strays_aside();
    // Erases the entries that are nobody's: no session's and none set aside. Of an id whose log set aside could not be
    // read none goes, for which were its is not known.
    [[nodiscard]] Status sweep();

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
    void look();    // the generations there are
    [[nodiscard]] Status read_log(const std::string& sid, Log& out) const;
    // `in_one`: the bytes of entries the commit's last transaction has so far; those this session leaves to it are added.
    [[nodiscard]] Status plan(const SessionSnapshot& snap, std::size_t& in_one, Plan& out);
    [[nodiscard]] Status stage(store::Transaction& tx, const Plan& plan) const;
    [[nodiscard]] Status erase_all(const std::vector<std::string>& keys);

    store::Store& store_;
    std::size_t piece_bytes_;
    const std::uint64_t* now_ms_;
    std::map<std::string, Log> logs_;
    std::map<std::string, std::uint64_t> highest_;   // the highest generation any entry of an id is or was in
};

// The session as one record with its transcript in it (encode_session_record), for a reader that wants the whole: tests and
// tools. nullopt: there is none, or it is corrupt.
[[nodiscard]] std::optional<store::Record> whole_session_record(store::Store& store, const std::string& session_id);

}  // namespace nexus::app::drivers
