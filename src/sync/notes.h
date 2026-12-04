// Notes: an AI's wakes and the board (docs/notes.md; models/Notes.tla). Pure: no clock, no file, no OS; times are
// arguments, in Unix milliseconds, UTC.
//
// A wake is a timed message: nexus_bus_send with `at` (a UTC time) or `in` (a duration), to the sending AI itself or to
// one other nexus AI. nexus holds it and delivers it once, as a turn, at its time or after, never into an open turn:
// "Note from <author>, set for <time> (posted <time>; id nw-N)", its text in a bus envelope. Until then the sender sees
// it in `scheduled` and may `cancel` it, and a wake an AI set for itself shows it as waiting (its pip glows, and `who`
// says "waiting until <time>").
//
// The board is put on and taken off, never delivered: a note posted to no one is on the shared board every nexus AI
// sees; one posted to another AI is on that AI's part of the board, seen by it and by the poster; one posted to the
// poster itself is private. A note may carry files, copied into the board's store when it is posted. Posting never
// puts anything into a turn and never wakes anyone. `take` is atomic: exactly one taker wins, and every other is told
// who took it and when (a shared note can be a task that friends claim); anyone who sees a shared note may take it,
// and a note to one AI is taken by its poster or that AI.
//
// Both persist with the server (server/note_store.h), across driver restarts, swaps and installs.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nexus::sync {

inline constexpr std::size_t kMaxNoteChars = 4000;             // a note's or a wake's text, in characters (UTF-8)
inline constexpr std::size_t kBoardShown = 20;                 // `board` lists the newest this many open notes
inline constexpr std::size_t kMaxOpenPerAuthor = 50;           // pending wakes, and open board notes, each
inline constexpr std::uint64_t kMaxWakeAheadMs = 30ull * 24 * 60 * 60 * 1000;
inline constexpr std::uint64_t kMaxFileBytes = 10ull * 1024 * 1024;
inline constexpr std::uint64_t kMaxNoteBytes = 50ull * 1024 * 1024;
inline constexpr std::size_t kMaxFilesPerNote = 20;
// A taken note's record is kept this long, so a late taker is told who took it; then it is dropped.
inline constexpr std::uint64_t kTakenKeptMs = 30ull * 24 * 60 * 60 * 1000;

struct Wake {
    std::string id;         // nw-<epoch>-<n>, never reused
    std::string author, to; // nexus AI names; to == author is a wake for oneself
    std::uint64_t posted = 0, due = 0;
    std::string subject, body;
    // Its author's name for it (Emma, 2026-12-02): a slug; a wake posted with the key of one its author has pending
    // replaces it, so a timer set again is one timer, never a stack of stale ones. Empty: none.
    std::string key{};
    // The session it was set in, for a wake an AI set for itself: it comes back to that session while it is open, with
    // several of the AI's sessions open (Hub::wakeSession). 0: none, or a wake from before (it goes to the AI's
    // first session). Kept in the file as a record of its own after the wake's ("wake-session"), so a wake without one
    // is written as before.
    std::uint64_t session = 0;
    bool operator==(const Wake&) const = default;
};

struct NoteFile {
    std::string name;       // a plain file name, unique in its note
    std::uint64_t size = 0;
    bool operator==(const NoteFile&) const = default;
};

struct BoardNote {
    std::string id;         // nb-<epoch>-<n>, never reused
    std::string author;
    std::string to;         // empty: the shared board
    std::uint64_t posted = 0;
    std::string text;
    std::vector<NoteFile> files;
    std::string takenBy;    // empty while it is on the board
    std::uint64_t takenAt = 0;
    bool operator==(const BoardNote&) const = default;
};

struct Notes {
    std::uint64_t next = 1;     // the next id's number, for wakes and notes alike
    // This store's own: 16 hex digits drawn when its file is begun (NoteStore::open), in every id after the prefix, so
    // that an id is never used twice, even by a store begun again after its file was lost (a wake's delivery receipt
    // names its id: a reused one would read as delivered; cold review 2026-12-02). Empty: ids without one.
    std::string epoch;
    std::vector<Wake> wakes;    // pending, in posting order
    std::vector<BoardNote> board;
    bool operator==(const Notes&) const = default;
};

// "2026-12-02T16:45:00Z"; empty for 0.
std::string utcTime(std::uint64_t unixMs);
// "2026-12-02 16:45 UTC", as `who` shows a time (Hub::resetText); empty for 0.
std::string utcMinute(std::uint64_t unixMs);
// A UTC time, "YYYY-MM-DDTHH:MM[:SS]Z" (the Z is required: times are UTC).
std::optional<std::uint64_t> parseUtc(const std::string& text);
// A duration: one or more <number><unit>, unit s, m, h or d ("40m", "1h30m", "2d"); positive.
std::optional<std::uint64_t> parseDuration(const std::string& text);
// UTF-8 characters in text (bytes that do not begin a character are not counted).
std::size_t characters(const std::string& text);

// A wake's due time from `at` or `in` (exactly one given), checked against now and the 30-day limit; nullopt with why.
std::optional<std::uint64_t> wakeTime(const std::string& at, const std::string& in, std::uint64_t now, std::string* why);

// Post a wake; its id, or empty with why. `isAI` says whether a name is a nexus AI. With a `key` (a slug: a-z, 0-9
// and -, at most 64, starting with a letter or digit), a pending wake of the same author and key is replaced, its id
// put in *replaced.
std::string postWake(Notes& notes, const std::string& author, const std::string& to, const std::string& subject,
                     const std::string& body, std::uint64_t due, std::uint64_t now, bool toIsAI, std::string* why,
                     const std::string& key = {}, std::string* replaced = nullptr, std::uint64_t session = 0);
// Whether `key` is a wake's key as postWake takes it.
bool wakeKey(const std::string& key);
// The wakes due at now, earliest first (ties by posting order).
std::vector<Wake> dueWakes(const Notes& notes, std::uint64_t now);
// A due wake's pass (Hub::deliverNote; models/Notes.tla Deliver): Done when its delivery's receipt is in the store
// already (delivered before a crash kept the notes from saying so: never again, FiresOnce); Wait while its recipient
// has a turn open or cannot take a message now (NoMidTurn); else Deliver.
enum class WakeStep { Wait, Deliver, Done };
WakeStep wakeStep(bool recipientBusy, bool delivered);
// Remove a wake (delivered): false when it was not pending.
bool removeWake(Notes& notes, const std::string& id);
// Cancel a wake, by its author or its recipient: the line to answer with; false with why.
bool cancelWake(Notes& notes, const std::string& ai, const std::string& id, std::string* why);
// The earliest wake `ai` set for itself, pending; 0 for none (its pip glows while there is one).
std::uint64_t waitingUntil(const Notes& notes, const std::string& ai);
// The prompt a wake is delivered as.
std::string wakePrompt(const Wake& w);
// `scheduled`: the wakes `ai` set and the ones set for it, pending.
std::string scheduledText(const Notes& notes, const std::string& ai);

// Whether `ai` sees note n on its board (and may read it): shared, posted by it, or posted to it.
bool sees(const BoardNote& n, const std::string& ai);
// Post a note; its id, or empty with why. `to` empty: the shared board. Files as the store copied them.
std::string postNote(Notes& notes, const std::string& author, const std::string& to, const std::string& text,
                     const std::vector<NoteFile>& files, std::uint64_t now, bool toIsAI, std::string* why);
// The note `ai` may see by id, on the board (not taken); nullptr with why.
const BoardNote* noteFor(const Notes& notes, const std::string& ai, const std::string& id, std::string* why);
// Take a note off the board, atomically: true for the one taker that wins; false with why ("already taken by <ai> at
// <time>", or not on the taker's board). Shared: anyone; to one AI: its poster or that AI.
bool takeNote(Notes& notes, const std::string& ai, const std::string& id, std::uint64_t now, std::string* why);
// Drop taken notes' records older than kTakenKeptMs.
void dropOldTaken(Notes& notes, std::uint64_t now);
// `board`: the open notes `ai` sees, newest first, at most kBoardShown, one line each (id, time, author, recipient,
// files, first line) under Shared, For you, Private and Posted by you for others, then how many more are open (Emma,
// 2026-12-02). `all` (`board all`): every one, the taken ones too, with who took them and when.
std::string boardText(const Notes& notes, const std::string& ai, bool all = false);
// `board read <id>`: the whole note, its files listed.
std::string readText(const BoardNote& n);

// The notes as the store keeps them (a text of length-prefixed fields), and back; nullopt for a text this build does
// not read. The record kinds are the ones every build since the notes reads (next, epoch, wake, note): the sessions
// wakes come back to are kept beside them (encodeWakeSessions), so a server rolled back to an older build reads the
// notes whole and sends those wakes to the AI's continuing session.
std::string encodeNotes(const Notes& notes);
std::optional<Notes> decodeNotes(const std::string& text);
// The file beside the notes (note_store.h notes.sessions): each wake's session, by its id, for the wakes that have one.
// applyWakeSessions sets them on `notes`; false, and nothing set, for a text this build does not read.
std::string encodeWakeSessions(const Notes& notes);
bool applyWakeSessions(Notes& notes, const std::string& text);

} // namespace nexus::sync
