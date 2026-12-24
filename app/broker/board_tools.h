// nexus application, layer A7: the board's MCP surface (nexus_bus_status board, board all, board post, board read,
// board save, board take), v1's behaviour (main: src/server/drivers.cpp notesQuery, src/server/note_store.cpp,
// src/sync/notes.cpp; docs/notes.md) on v2's parts: the notes live in the A9 bus (BoardHost below, over BusEngine and
// the A2 store), files move only through confined_io.h, and the caller is the server-bound CallerContext, never a
// field of the call.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "app/broker/board_files.h"
#include "app/broker/json.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker {

inline constexpr std::size_t kBoardShownNotes = 20;                     // board lists the newest this many open notes
inline constexpr std::size_t kBoardMaxFilesPerNote = 20;
inline constexpr std::uint64_t kBoardMaxFileBytes = 10ull * 1024 * 1024;  // 10 MB each attached file
inline constexpr std::uint64_t kBoardMaxNoteBytes = 50ull * 1024 * 1024;  // 50 MB all of a note's

struct BoardFileInfo {
    std::string name;
    std::uint64_t size = 0;
    std::string sha256;
    std::string place;  // in BoardFiles
};

struct BoardNoteInfo {
    std::string id, author, to;  // to: empty on the shared board; == author when private
    std::uint64_t posted_ms = 0;
    std::string text;
    std::vector<BoardFileInfo> files;
    std::string taken_by;
    std::uint64_t taken_ms = 0;
};

// What the board's notes and files are kept in. Every call names the caller's AI as the server bound it.
class BoardHost {
public:
    virtual ~BoardHost() = default;
    // Every note `ai` may see, in posting order (oldest first), taken ones too.
    virtual bool visible(const std::string& ai, std::vector<BoardNoteInfo>& out, std::string& why) = 0;
    // The configured AI `name` names (canonical spelling into `canonical`), or false.
    virtual bool is_ai(const std::string& name, std::string& canonical) = 0;
    // Whether a note of `ai` could be posted, but for its files: asked before any file is copied.
    virtual bool may_post(const std::string& ai, const std::string& to, const std::string& text, std::string& why) = 0;
    // Puts a note on (to empty: shared; to == ai: private), naming `files`, which are staged and synced in `stage`
    // (null for none) and stay there when the note is, or may be, on; its id into `id`.
    virtual bool post(const std::string& ai, const std::string& to, const std::string& text,
                      const std::vector<BoardFileInfo>& files, BoardFiles::Stage* stage, std::string& id,
                      std::string& why) = 0;
    // Where the notes' files are; null when this board keeps none. A worker may hold it past the host's end.
    virtual std::shared_ptr<BoardFiles> files() = 0;
    // Takes a note off, in one step: of any number of takers exactly one gets true. A loser's why names the taker.
    // `outdated`: a place of each note whose record went with it (taken 30 days ago), for BoardFiles::drop.
    virtual bool take(const std::string& ai, const std::string& note_id, std::vector<std::string>& outdated,
                      std::string& why) = 0;
    // The caller's own temporary directory, as an attach source beside its work directory; empty when none.
    virtual std::string own_temp(const CallerContext& caller) = 0;
};

bool is_board_action(const std::string& action);

// A board verb that copies files, in two steps: `work` on a worker thread, which touches only files, and then `finish`
// on the loop. A job dropped before `finish` leaves no file of a post behind.
struct BoardFileJob {
    std::function<void(const std::atomic<bool>& cancel)> work;
    std::function<BrokerInfraResult()> finish;
    // In place of both, when the work could not be run: what is so, for the caller.
    std::function<BrokerInfraResult(const std::string& why)> not_run;
};
// Begins one board verb on the loop: its answer, or nothing and the job that is left.
std::optional<BrokerInfraResult> begin_board(const CallerContext& caller, const std::string& action,
                                             const JsonValue& args, const BrokerDirectory& dir, BoardHost* host,
                                             BoardFileJob& job);

// One board verb for `caller`, its files copied before it answers (a transport with no deferred replies). `dir` gives
// the caller's work directory (dir.ai_work_root_base/<ai>) and the fences.
BrokerInfraResult handle_board(const CallerContext& caller, const std::string& action, const JsonValue& args,
                               const BrokerDirectory& dir, BoardHost* host);

// v1's texts, from the notes `ai` sees (posting order).
std::string board_list_text(const std::vector<BoardNoteInfo>& notes, const std::string& ai, bool all);
std::string board_read_text(const BoardNoteInfo& n);
std::string board_utc_time(std::uint64_t unix_ms);

}  // namespace nexus::app::broker
