// v1.0.80 src/transcript_find.h, carried (piece W2); an entry is known here by its kind, length and sequence alone.
//
// The find bar's matches over one AI tab's transcript (Command-F, docs/ui-configuration.md "Finding in the
// transcript"). The window holds the whole transcript: the link fetches every entry older than the server's tail in
// pages until it has them all (link/client_port.h requestHistory), so the search runs here, over what is loaded, and
// a match in history still arriving is found when it arrives. The text searched is each entry's displayed text, as
// units (a paragraph's runs, a bus message's sender line), so that a match is one the view can light: a match never
// spans two units. Case is folded for ASCII letters; every other byte matches itself.
//
// The cursor is a match's identity, not its place in the list: its entry (by its index on the server, FindEntry::origin,
// else its place in the window's transcript) and its ordinal within that entry. So entries arriving after it, or
// before it (history), or the query's matches elsewhere changing, leave it on the same match. When its match is gone
// (its entry cleared away), it moves to the next match after where it stood, else the last. A new query starts on the
// newest match. app/window/models/FindCursor.tla is the model;
// app/window/tests/find_walk.cpp binds this code to it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nexus::app::window {

// What the finder knows of an entry: its text comes from `units`, asked for when it is wanted.
struct FindEntry {
    std::uint8_t kind = 0;
    std::size_t size = 0;       // bytes of its text: an entry that grows is read again
    std::uint64_t origin = 0;   // its sequence on the server, 0 for the window's own
};

struct FindMatch {
    std::uint64_t origin = 0;   // the entry's FindEntry::origin (0: the window's own entry, known by its place)
    std::size_t entry = 0;      // its place in the transcript as last counted
    std::uint32_t ordinal = 0;  // its place among the entry's matches, from 0
    bool operator==(const FindMatch& o) const {
        return origin == o.origin && entry == o.entry && ordinal == o.ordinal;
    }
};

class TranscriptFind {
public:
    // The searchable units of the entry at a place (its displayed texts, in order).
    using Units = std::function<std::vector<std::string>(std::size_t entry)>;
    static constexpr std::size_t kMaxQueryBytes = 256;
    static constexpr std::size_t kMaxMatches = 100000;   // past it, counting stops: the count says "at least"

    // A new query (cut at kMaxQueryBytes, at a character): the next count starts on its newest match.
    void setQuery(std::string_view query);
    const std::string& query() const { return query_; }

    // Counts the query's matches over `entries`, each entry's text given by `units`. Keeps the cursor on its match
    // (see above). Cheap to call each frame: it counts again only when the query, the transcript's generation or its
    // length changed since the last count, or `force`. A count asks `units` only for an entry it has not seen: an
    // entry from the server (FindEntry::origin) keeps its units and its count of the query while its kind and length stay,
    // so that a reply streaming in, or history arriving, sets only what changed, and a new query searches the units
    // kept (docs/frame-budget.md, the audit of 2026-12-02).
    //
    // `budget` is the bytes of entries from the server whose units a call may make: the newest first, the rest left for
    // the next calls (pending()), and counted once made. So the bar never holds a frame to read a long transcript: it
    // starts making units when it opens, with no query yet, and a query's first key counts what is made, the newest
    // entries first, its count growing over the next frames as the rest are made. The cursor is a match's identity, so
    // the matches counted later leave it where it is, as history arriving does.
    void refresh(const std::vector<FindEntry>& entries, std::uint64_t generation, const Units& units, bool force = false,
                 std::size_t budget = SIZE_MAX);
    // Some entries from the server have no units made yet: the next refresh makes more and counts again.
    bool pending() const { return pending_; }
    // Lets go of every entry's kept units: what `units` makes of an entry changed (hide mode, the transcript's style),
    // or the bar moved to another tab, whose entries are others.
    void forget() { kept_.clear(); }

    void next();        // the next match, newer, wrapping to the oldest
    void previous();    // the previous match, older, wrapping to the newest

    std::size_t count() const { return matches_.size(); }
    bool capped() const { return capped_; }
    // The cursor's place in the matches, from 0; none when there are none.
    std::optional<std::size_t> position() const { return cursor_; }
    const FindMatch* current() const { return cursor_ ? &matches_[*cursor_] : nullptr; }
    // How many matches the entry at a place holds, as last counted.
    std::uint32_t matchesIn(std::size_t entry) const;
    const std::vector<FindMatch>& matches() const { return matches_; }

    // The byte offsets where `query` (case folded as above) starts in `text`, without overlap.
    static std::vector<std::size_t> find(std::string_view text, std::string_view query);

    // For the walk's faulty finder (FindCursor.tla Fault "ordinal"): the cursor kept as its place in the list.
    bool keepOrdinal = false;

private:
    std::string query_;
    std::vector<FindMatch> matches_;
    std::optional<std::size_t> cursor_;
    std::optional<FindMatch> held_;     // the cursor's match, carried across counts
    bool fresh_ = true;                 // a new query: the next count starts on the newest match
    bool capped_ = false;
    std::uint64_t generation_ = ~std::uint64_t(0);
    std::size_t counted_ = 0;
    // An entry from the server as last counted, by its FindEntry::origin: its units (case folded), and its matches of the query whose
    // serial is `query` (querySerial_).
    struct Kept {
        std::uint8_t kind = 0;
        std::size_t size = 0;
        std::vector<std::string> units;
        std::uint64_t query = 0;
        std::uint32_t count = 0;
    };
    std::unordered_map<std::uint64_t, Kept> kept_;
    std::uint64_t querySerial_ = 1;
    bool pending_ = false;
};

}  // namespace nexus::app::window
