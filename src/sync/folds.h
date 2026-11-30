// A bus message's fold: whether the transcript shows it as one line (its sender, subject and size) or whole. The
// server holds the person's choice for each message (FoldTable, in Hub, per session), and every window of that server
// shows it (sync/sessions.h SessionView::folds); a message nobody chose for shows the window's default (collapsed when
// longer than the client policy's transcript_style.bus_collapse_bytes). A window shows its own choice at once and keeps
// showing it until the server's state says it applied that choice's action, so a state from before the choice never
// flips it back (FoldView). models/Folds.tla is the model; tests/model/fold_walk.cpp binds this code to it.
//
// Not durable: the table lives in the server's memory, as a session's activity does, and a server that starts again
// shows every message at its default. A change of the conversation's context (its transcript cleared) drops the
// session's table, since its indexes then name other messages.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::sync {

// One bus message's fold as the server holds it: its index in the session's transcript, and whether it is collapsed.
struct Fold {
    std::uint64_t index = 0;
    bool collapsed = false;
    bool operator==(const Fold&) const = default;
};

// The words a SetFold action carries in its text (sync/actions.h).
inline constexpr std::string_view kFoldCollapsed = "collapsed";
inline constexpr std::string_view kFoldExpanded = "expanded";

// The server's folds of one session, in index order. At most kMaxFolds: past it the lowest index (the oldest message)
// goes back to its default, so the table is bounded and a fold is never refused for room.
class FoldTable {
public:
    static constexpr std::size_t kMaxFolds = 4096;
    explicit FoldTable(std::size_t cap = kMaxFolds) : cap_(cap) {}
    void set(std::uint64_t index, bool collapsed);
    void clear() { folds_.clear(); }
    const std::vector<Fold>& folds() const { return folds_; }

private:
    std::size_t cap_;
    std::vector<Fold> folds_;
};

// A window's folds of the session one AI tab shows. A key is a server transcript index (Entry::origin - 1), or, for
// an entry the window made itself (no server: origin 0), kLocalKey with its place in the window's transcript, which
// never goes to a server.
class FoldView {
public:
    static constexpr std::uint64_t kLocalKey = std::uint64_t(1) << 63;
    static std::uint64_t key(std::uint64_t origin, std::size_t index) { return origin ? origin - 1 : kLocalKey | index; }

    // Whether the message with `key` shows collapsed: the person's choice not yet applied by the server, else the
    // server's fold, else the window's choice made with no server, else `byDefault`.
    bool collapsed(std::uint64_t key, bool byDefault) const;
    // The person chose `collapsed` for the message with `key`. `action` is the number the link gave its SetFold
    // (sync/actions.h), or 0 when nothing was sent (no server, or an entry of the window's own): then the choice is the
    // window's alone, and stays.
    void choose(std::uint64_t key, bool collapsed, std::uint64_t action);
    // A state from the server: its folds for the session, and the number of the next of this window's actions it will
    // apply (Sessions::nextAction). A choice whose action is below that number was applied (or refused): the server's
    // fold says what it is now.
    void server(const std::vector<Fold>& folds, std::uint64_t nextAction);
    // The conversation's transcript was cleared or replaced (a new context): every fold of it goes.
    void clear();

    // For the walk (tests/model/fold_walk.cpp): the choices not yet applied.
    std::size_t pending() const { return pending_.size(); }
    // For the walk's faulty window (Folds.tla Fault "drop-early"): a state from the server drops every pending choice.
    bool dropEarly = false;

private:
    struct Pending {
        bool collapsed;
        std::uint64_t action;
    };
    std::map<std::uint64_t, Pending> pending_;
    std::map<std::uint64_t, bool> server_;
    std::map<std::uint64_t, bool> local_;
};

} // namespace nexus::sync
