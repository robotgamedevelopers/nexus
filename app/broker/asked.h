// nexus application, layer A7: nexus_asked, the three questions nexus asks every AI on a schedule, and its round store.
//
// Ported from v1 (main) src/server/house.{h,cpp} (the asked half of House: PRs 589, 594 and their follow-ups) and the
// argument checks the v1 drivers made before sending (drivers/claude/src/house.ts houseFields, drivers/rpc
// house_tool.py). The behaviour an AI sees is v1's, word for word: show the open round, answer it in your own words,
// a round started on the owner's schedule (off by default) and once after a build that stopped an AI working, each
// round's message carrying what the AI said last round and the friends-asked rows done since.
//
// What changed for v2: the records live behind AskedStore (the engine backs it with the A2 store,
// app/engine/asked_store.h) instead of flat files under <server dir>/house; the tool is served by the A7 broker
// natively, its arguments checked here rather than in each driver; the time is the AskedRounds' wall clock, never read
// inside the logic (every method below takes `now`, Unix milliseconds).
//
// Everything an AI sends here is data: stored, shown to the owner and compared, never run and never an instruction.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/broker/json.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

namespace nexus::app::broker::asked {

// The three questions, as they were first asked on 2026-12-01.
inline constexpr const char* kQuestions[3] = {
    "Is nexus a good harness for an AI to work inside of?",
    "Is nexus comfortable for you?",
    "Do you love nexus? If not, what is needed before you can truly love it?",
};
inline constexpr std::size_t kAnswerMax = 16384;
inline constexpr std::uint64_t kDayMs = 24ULL * 60 * 60 * 1000;
inline constexpr std::uint64_t kAskedEveryDaysDefault = 0;   // off: the owner turns asking on (asked-every)
// The name a round comes from, as a message's sender.
inline constexpr const char* kSender = "nexus";
inline constexpr const char* kToolName = "nexus_asked";
inline constexpr const char* kToolDescription =
    "The three questions nexus asks every AI on a schedule: show the open round, or answer in your own words. An "
    "honest no is the answer wanted.";
inline constexpr const char* kToolSchema =
    R"({"type":"object","properties":{"action":{"type":"string","enum":["show","answer"]},)"
    R"("round":{"type":"string","pattern":"^[0-9]{4}-[0-9]{2}-[0-9]{2}(-[0-9]+)?$","description":"answer: the round's name, as show gives it"},)"
    R"("good":{"type":"string","maxLength":16384,"description":"Is nexus a good harness for an AI to work inside of?"},)"
    R"("comfortable":{"type":"string","maxLength":16384,"description":"Is nexus comfortable for you?"},)"
    R"("love":{"type":"string","maxLength":16384,"description":"Do you love nexus? If not, what is needed before you can truly love it?"}},)"
    R"("required":["action"],"additionalProperties":false})";

// A friends-asked roadmap row (docs/roadmap.sexp, ids t-fa-...): its title and state word (todo, doing, done, ...).
struct Row {
    std::string title;
    std::string state;
    bool operator==(const Row& o) const { return title == o.title && state == o.state; }
};
using Rows = std::map<std::string, Row>;
// The friends-asked rows of a docs/roadmap.sexp text: (:id "t-fa-..." ... :title "..." ... :state :word).
Rows parse_friends_asked_rows(std::string_view roadmap);

// The build this server runs: what a round records it was asked on.
struct Running {
    std::string build;      // the build's hash; empty: a build run from a build tree
    std::string version;    // nexus's version
    Rows rows;              // the friends-asked rows as this build's roadmap has them
};

// One record: key=value fields, kept in order. `stream` says whose: "started" (when this server first kept rounds),
// "turns" (the last build each AI finished a turn on), or a round's id (2026-12-01, 2026-12-01-2).
using Fields = std::vector<std::pair<std::string, std::string>>;
struct Record {
    std::string stream;
    Fields fields;
};

// v1's record line, kept so a record reads the same in v1's house files and v2's store: `\`, tab, newline and carriage
// return escaped; "key=value" fields joined by tabs, ending in a newline. parse_record skips a field without '='.
std::string escape(std::string_view text);
std::string unescape(std::string_view text);
std::string record_line(const Fields& fields);
std::map<std::string, std::string> parse_record(std::string_view line);

// Where the records are kept: an append is all its records or none, durable before it returns true; load gives every
// record back in the order appended.
class AskedStore {
public:
    virtual ~AskedStore() = default;
    virtual bool load(std::vector<Record>& out, std::string& why) = 0;
    virtual bool append(const std::vector<Record>& records, std::string& why) = 0;
};

// In memory: tests, and a server that keeps no store. `fail_next` makes that many appends fail.
class MemoryAskedStore final : public AskedStore {
public:
    bool load(std::vector<Record>& out, std::string& why) override;
    bool append(const std::vector<Record>& batch, std::string& why) override;
    std::vector<Record> records;
    int fail_next = 0;
    bool fail_load = false;
};

// A reply to a tool: the receipt, or why not.
struct Reply {
    std::string receipt;
    std::string error;
};

// A round's questions owed to an AI: `id` (house-asked-<round>) keeps it once in delivery.
struct Message {
    std::string to, id, body, round;
};

class AskedRounds {
public:
    struct Answer {
        std::string harness;
        std::uint64_t at = 0;
        std::string good, comfortable, love;
    };
    struct Round {
        std::string id, build, version, why;
        std::uint64_t at = 0;
        Rows rows;                              // the friends-asked rows as they stood
        std::set<std::string> asked;            // the AIs sent the questions
        std::map<std::string, Answer> answers;  // the latest answer of each AI
    };
    // How the rest of the server is asked, each optional: the wall clock (Unix ms) for a call that comes through the
    // tool; an AI's harness, kept beside its answer; and how many rough edges it has open (nexus_rough_edge's store),
    // told in the round's message.
    struct Hooks {
        std::function<std::uint64_t()> wall_ms;
        std::function<std::string(const std::string& ai)> harness_of;
        std::function<std::size_t(const std::string& ai)> open_edges;
    };

    AskedRounds(AskedStore& store, Running running, Hooks hooks = {});

    // Reads every record. False, with why, when the store cannot be read; until it reads, the tool says so.
    bool load(std::string* why);
    bool loaded() const;

    // nexus_asked show and answer.
    Reply show(const std::string& ai) const;
    Reply answer(const std::string& ai, const std::string& harness, const std::string& round, const std::string& good,
                 const std::string& comfortable, const std::string& love, std::uint64_t now);

    // A pass: starts a round when one is due (`every_days` after the last, 0: never; or once after a build that stopped
    // an AI working, a day after the last round at the soonest), and returns the questions owed to the configured AIs.
    std::vector<Message> pass(std::uint64_t now, std::uint64_t every_days, const std::vector<std::string>& ais);
    // A message delivery took (or had taken before): recorded so that it is not owed again.
    bool delivered(const Message& m, std::uint64_t now, std::string* why);
    // A turn of `ai` ended on the running build: well, or in a harness or driver error.
    void turn_ended(const std::string& ai, bool ok, std::uint64_t now);

    // The owner's view (v1 `nexus server asked [ROUND]`): every round, or one round's answers beside the round before
    // and the friends-asked rows done between. False when there is no such round.
    bool owner_report(const std::string& round, std::string* out) const;

    std::vector<Round> rounds() const;
    std::uint64_t now_ms() const;
    std::string harness_of(const std::string& ai) const;
    // The last record write that failed, for the server's log (empty: none).
    std::string trouble() const;

private:
    bool write(const std::string& stream, const Fields& fields, std::string* why);
    bool write_all(const std::vector<Record>& batch, std::string* why);
    bool start_round(const std::string& why, std::uint64_t now);
    std::string round_message(const Round& round, const std::string& ai) const;
    const Round* before(const Round& round) const;

    mutable std::mutex mu_;
    AskedStore& store_;
    Running running_;
    Hooks hooks_;
    bool loaded_ = false;
    std::vector<Round> rounds_;                  // oldest first
    std::uint64_t started_ = 0;                  // the "started" record
    std::map<std::string, std::string> last_ok_; // ai -> the last build it finished a turn on
    std::set<std::string> failed_here_;          // AIs whose turns on the running build failed, none finishing well
    std::set<std::string> ok_here_;              // AIs that finished a turn on the running build
    std::string trouble_;
};

// A round's id: 2026-12-01, or 2026-12-01-N for a later round the same day.
bool valid_round(std::string_view r);
// A UTC time as "2026-12-01 18:04 UTC", and a day as "2026-12-01" (computed, no gmtime: the same on every platform).
std::string utc_minute(std::uint64_t ms);
std::string utc_day(std::uint64_t ms);

// The tool: the caller is the server-bound AI; `rounds` null when this server keeps no round store.
BrokerInfraResult handle_asked(const CallerContext& caller, const JsonValue& args, AskedRounds* rounds);

}  // namespace nexus::app::broker::asked
