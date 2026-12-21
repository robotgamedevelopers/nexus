// The house an AI lives in, made theirs to read and shape (docs/house.md): the rough edges the AIs report
// (nexus_rough_edge), told back to each reporter once a build holding the fix is serving, and the three questions
// asked again on a schedule (nexus_asked). Everything an AI sends here is data: stored, shown to the builders and
// compared, never run and never taken as an instruction.
//
// The rough edge's life (models/RoughEdge.tla): a report is on disk before its receipt is given (NeverLost); an AI is
// told an edge is fixed only by a server running a build whose source lists it in docs/rough-edges-fixed.txt
// (ToldOnlyIfFixed), once per AI and edge (TellOnce). The tell itself is a bus message the hub keeps exactly once by
// its id (sync::Hub::receiveHouse); House only says which are owed and records each once delivered.
//
// The files, under <server dir>/house, are this server's alone: one record per line, appended and fsynced, each a line
// of tab-separated key=value fields (escape()). A last line without its newline is a write a crash cut, and is not a
// record. The clock is an argument everywhere (Unix milliseconds): nothing here reads the time.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::broker::house {

using Fields = std::vector<std::pair<std::string, std::string>>;

// `\`, tab, newline and carriage return as `\\`, `\t`, `\n` and `\r`; every other byte as it is.
std::string escape(std::string_view text);
std::string unescape(std::string_view text);
// One record: "key=value" fields joined by tabs, ending in a newline. A key is lowercase letters and '-'.
std::string recordLine(const Fields& fields);
// The fields of one record line (without its newline); a field without '=' is skipped.
std::map<std::string, std::string> parseRecord(std::string_view line);
// The complete lines of `text`: a last line without its newline is dropped.
std::vector<std::string_view> completeLines(std::string_view text);

// What a placed build holds of its source (`drivers/source/` in the build's folder, staged by setup): the facts its
// NEXUS-SOURCE file gives, the edges its docs/rough-edges-fixed.txt lists, and the friends-asked rows of its
// docs/roadmap.sexp.
struct Row {
    std::string title;
    std::string state;      // the roadmap's state word: todo, doing, done, ...
    bool operator==(const Row& other) const { return title == other.title && state == other.state; }
    bool operator!=(const Row& other) const { return !(*this == other); }
};
struct Source {
    std::string dir;        // the source folder; empty: this build holds none
    std::string build;      // the build's hash
    std::string version;    // nexus's version, as the source's CMakeLists.txt gives it
    std::string commit;
    bool uncommitted = false;
    std::size_t files = 0;
    std::map<std::string, std::string> fixed;   // edge id -> the line saying what changed
    std::map<std::string, Row> rows;            // friends-asked task id (t-fa-...) -> its title and state
};
// The texts parsed: NEXUS-SOURCE, docs/rough-edges-fixed.txt and docs/roadmap.sexp (each may be empty).
Source parseSource(std::string dir, std::string build, std::string_view facts, std::string_view fixedList,
                   std::string_view roadmap);
// The same, read from `<buildFolder>/source`; dir empty when the build holds no source.
Source readSource(const std::string& buildFolder, const std::string& build);

// "re-" and eight hex digits of the edge's words: the same did and happened, ignoring case, runs of white space and a
// final full stop, are the same edge whoever reports it.
std::string edgeId(std::string_view did, std::string_view happened);

// The three questions, as they were first asked on 2026-12-01.
inline constexpr const char* kQuestions[3] = {
    "Is nexus a good harness for an AI to work inside of?",
    "Is nexus comfortable for you?",
    "Do you love nexus? If not, what is needed before you can truly love it?",
};
inline constexpr std::size_t kEdgeTextMax = 4096;
inline constexpr std::size_t kAnswerMax = 16384;
inline constexpr std::uint64_t kDayMs = 24ULL * 60 * 60 * 1000;
inline constexpr std::uint64_t kAskedEveryDaysDefault = 0;   // off: the owner turns asking on (asked-every)
// The name a tell or a round comes from, as a bus message's sender.
inline constexpr const char* kSender = "nexus";

// How House writes: appends `text` to `path` and makes it durable (fsync), making the file (0600, with `header` as its
// first line) and its directory (0700) when they are not there. False, with why, when it is not durable. A test or the
// walk gives a fake that can fail.
struct Disk {
    std::function<bool(const std::string& path, const std::string& header, const std::string& text, std::string* why)> append;
    // The whole file, or false when it is not there.
    std::function<bool(const std::string& path, std::string* text)> read;
    // The names in a directory (none when it is not there).
    std::function<std::vector<std::string>(const std::string& dir)> list;
};
Disk posixDisk();

// A reply to a tool: the receipt, or why not.
struct Reply {
    std::string receipt;
    std::string error;
};

// A bus message House owes an AI: a tell or a round's questions. `id` keeps it once (sync::Hub::receiveHouse).
struct Message {
    enum class Kind { Tell, Round } kind = Kind::Tell;
    std::string to, id, body;
    std::string edge;       // Tell: the edge
    std::string round;      // Round: the round
};

class House {
public:
    struct Report {
        std::string ai, harness, build, version, often;
        std::uint64_t at = 0;
        std::string did, happened, expected;    // this reporter's own words
    };
    struct Edge {
        std::string id;
        std::vector<Report> reports;            // the first is the one that made it
        std::string fixedBuild, fixedVersion, fixedLine;   // the first build seen listing it, by a server running it
        std::uint64_t fixedAt = 0;
        std::set<std::string> told;             // the AIs told it is fixed
    };
    struct Answer {
        std::string harness;
        std::uint64_t at = 0;
        std::string good, comfortable, love;
    };
    struct Round {
        std::string id, build, version, why;
        std::uint64_t at = 0;
        std::map<std::string, Row> rows;        // the friends-asked rows as they stood
        std::set<std::string> asked;            // the AIs sent the questions
        std::map<std::string, Answer> answers;  // the latest answer of each AI
    };

    // `dir` is <server dir>/house; `running` the source of the build this server runs (Source::dir empty: none).
    House(std::string dir, Disk disk, Source running);
    // The same, with `dir` asked again at every read and write: the server's <dir>/house where that directory is now,
    // held by descriptor (Server::dirNow). A server whose directory was moved while it runs keeps its house in the
    // moved one, and never makes the old name again (Disk::append makes the directories a path names).
    House(std::function<std::string()> dir, Disk disk, Source running);

    // Reads every file. False, with why, when one is there and cannot be read; a record kind not known is skipped.
    bool load(std::uint64_t now, std::string* why);

    // nexus_rough_edge report: recorded (a new edge, or one more report of the same edge), on disk before the
    // receipt. An edge already fixed in the running build is still recorded, and the receipt says it is fixed.
    Reply report(const std::string& ai, const std::string& harness, const std::string& did,
                 const std::string& happened, const std::string& expected, const std::string& often,
                 std::uint64_t now);
    // nexus_rough_edge mine: the AI's edges and their state.
    Reply mine(const std::string& ai) const;

    // nexus_asked show and answer.
    Reply show(const std::string& ai) const;
    Reply answer(const std::string& ai, const std::string& harness, const std::string& round,
                 const std::string& good, const std::string& comfortable, const std::string& love,
                 std::uint64_t now);

    // A pass: notes the edges the running build lists as fixed (once each), starts a round when one is due (`everyDays`
    // after the last, 0: never; or once after a build that stopped an AI working), and returns the messages owed to
    // the configured AIs `ais` (a tell to an AI no longer configured waits until it is back).
    std::vector<Message> pass(std::uint64_t now, std::uint64_t everyDays, const std::vector<std::string>& ais);
    // A message the hub took (or had taken before): recorded so that it is not owed again.
    bool delivered(const Message& m, std::uint64_t now, std::string* why);

    // A turn of `ai` ended on the running build: well, or in a harness or driver error.
    void turnEnded(const std::string& ai, bool ok, std::uint64_t now);

    const std::map<std::string, Edge>& edges() const { return edges_; }
    const std::vector<Round>& rounds() const { return rounds_; }
    const Source& running() const { return running_; }
    // The last record write that failed, for the server's log (empty: none).
    const std::string& trouble() const { return trouble_; }

private:
    bool write(const std::string& file, const char* header, const Fields& fields, std::string* why);
    bool startRound(const std::string& why, std::uint64_t now);
    std::string roundMessage(const Round& round, const std::string& ai) const;
    const Round* before(const Round& round) const;

    std::function<std::string()> dir_;
    Disk disk_;
    Source running_;
    std::map<std::string, Edge> edges_;
    std::vector<Round> rounds_;                 // oldest first
    std::uint64_t started_ = 0;                 // house/asked/started
    std::map<std::string, std::string> lastOk_; // ai -> the last build it finished a turn on
    std::set<std::string> failedHere_;          // AIs whose turns on the running build failed, none finishing well
    std::set<std::string> okHere_;              // AIs that finished a turn on the running build
    std::string trouble_;
};

// `nexus server edges [--roadmap]` and `nexus server asked [ROUND]`: what the files under `houseDir` hold, as text.
// Read only; they take no lock and change nothing.
int edgesCommand(const std::string& houseDir, bool roadmap, std::string* out);
int askedCommand(const std::string& houseDir, const std::string& round, std::string* out);

// A UTC time as "2026-12-01 18:04 UTC", and a day as "2026-12-01".
std::string utcMinute(std::uint64_t ms);
std::string utcDay(std::uint64_t ms);

} // namespace nexus::app::broker::house
