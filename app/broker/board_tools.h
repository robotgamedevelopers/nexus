// nexus application, layer A7: the board's MCP surface (nexus_bus_status board, board all, board post, board read,
// board save, board take), v1's behaviour (main: src/server/drivers.cpp notesQuery, src/server/note_store.cpp,
// src/sync/notes.cpp; docs/notes.md) on v2's parts: the notes live in the A9 bus (BoardHost below, over BusEngine and
// the A2 store), files move only through confined_io.h, and the caller is the server-bound CallerContext, never a
// field of the call.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

inline constexpr std::size_t kBoardShownNotes = 20;                     // board lists the newest this many open notes
inline constexpr std::size_t kBoardMaxFilesPerNote = 20;
inline constexpr std::uint64_t kBoardMaxFileBytes = 10ull * 1024 * 1024;  // 10 MB each attached file

struct BoardFileInfo {
    std::string name;
    std::uint64_t size = 0;
};

struct BoardNoteInfo {
    std::string id, author, to;  // to: empty on the shared board; == author when private
    std::uint64_t posted_ms = 0;
    std::string text;
    std::vector<BoardFileInfo> files;
    std::string taken_by;
    std::uint64_t taken_ms = 0;
};

struct BoardUpload {
    std::string name, bytes;
};

// What the board's notes and files are kept in. Every call names the caller's AI as the server bound it.
class BoardHost {
public:
    virtual ~BoardHost() = default;
    // Every note `ai` may see, in posting order (oldest first), taken ones too.
    virtual bool visible(const std::string& ai, std::vector<BoardNoteInfo>& out, std::string& why) = 0;
    // The configured AI `name` names (canonical spelling into `canonical`), or false.
    virtual bool is_ai(const std::string& name, std::string& canonical) = 0;
    // Puts a note on (to empty: shared; to == ai: private) with its files kept beside it; its id into `id`.
    virtual bool post(const std::string& ai, const std::string& to, const std::string& text,
                      const std::vector<BoardUpload>& files, std::string& id, std::string& why) = 0;
    // The bytes of a note's file.
    virtual bool file(const std::string& note_id, const std::string& name, std::string& bytes, std::string& why) = 0;
    // Takes a note off, in one step: of any number of takers exactly one gets true. A loser's why names the taker.
    virtual bool take(const std::string& ai, const std::string& note_id, std::string& why) = 0;
    // Drops the files of a note taken off (their bytes are in the taker's work directory).
    virtual void drop_files(const std::string& note_id) = 0;
    // The caller's own temporary directory, as an attach source beside its work directory; empty when none.
    virtual std::string own_temp(const CallerContext& caller) = 0;
};

bool is_board_action(const std::string& action);

// One board verb for `caller`. `dir` gives the caller's work directory (dir.ai_work_root_base/<ai>) and the fences.
BrokerInfraResult handle_board(const CallerContext& caller, const std::string& action, const JsonValue& args,
                               const BrokerDirectory& dir, BoardHost* host);

// v1's texts, from the notes `ai` sees (posting order).
std::string board_list_text(const std::vector<BoardNoteInfo>& notes, const std::string& ai, bool all);
std::string board_read_text(const BoardNoteInfo& n);
std::string board_utc_time(std::uint64_t unix_ms);

}  // namespace nexus::app::broker
