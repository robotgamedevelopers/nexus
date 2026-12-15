// nexus application, layer A7: nexus_rough_edge and its store, ported from v1 (src/server/house.{h,cpp}, nexus
// 1.0.73; docs/house.md "Saying something grates"). An AI says what grated: what it did, what happened, what it
// expected and how often. The report is kept before its receipt is given; `mine` lists the AI's edges and their
// state; and once a build whose source lists the edge in docs/rough-edges-fixed.txt is serving, every AI that reported
// it is owed one message saying so. Everything an AI sends here is data: stored, shown to the builders and compared,
// never run and never taken as an instruction.
//
// The rough edge's life is models/RoughEdge.tla, unchanged from v1: a report is on disk before its receipt
// (NeverLost); a tell is owed only while the running build lists the edge (ToldOnlyIfFixed); once per AI and edge
// (TellOnce). The tell is a bus message from "nexus" with a fixed upstream id (tell_upstream_id), which the v2 bus
// keeps once (BusEngine::send refuses a seen upstream id as duplicate_upstream), so a tell owed again after a crash
// between the send and its record is taken, not repeated; the store then records it as told.
//
// The file is v1's own: <server dir>/house/edges, header "nexus-house-edges 1", one record per line of tab-separated
// key=value fields (kind=report|fixed|told), so a v2 server reads the edges a v1 server kept, and the ids match v1's
// (the same SHA-256 of the same words). v2 writes it whole with core::platform::durable_replace (old bytes or new,
// never a mix) where v1 appended and fsynced; a last line without its newline (a v1 append a crash cut) is still not a
// record, and is dropped at the next write. The clock is an argument everywhere: nothing here reads the time.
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

namespace nexus::app::broker::rough_edge {

using Fields = std::vector<std::pair<std::string, std::string>>;

// `\`, tab, newline and carriage return as `\\`, `\t`, `\n` and `\r`; every other byte as it is (v1's escape()).
std::string escape(std::string_view text);
std::string unescape(std::string_view text);
// One record: "key=value" fields joined by tabs, ending in a newline.
std::string record_line(const Fields& fields);
// The fields of one record line (without its newline); a field without '=' is skipped.
std::map<std::string, std::string> parse_record(std::string_view line);
// The complete lines of `text`: a last line without its newline is dropped.
std::vector<std::string_view> complete_lines(std::string_view text);

// "re-" and eight hex digits of the edge's words: the same did and happened, ignoring case, runs of white space and a
// final full stop, are the same edge whoever reports it. Identical to v1's house::edgeId.
std::string edge_id(std::string_view did, std::string_view happened);

// What the build serving the AIs says of itself: its hash and version, and the edges its source's
// docs/rough-edges-fixed.txt lists as fixed (id -> the line saying what changed). Build empty: a build run from a
// build tree, which tells nobody.
struct RunningBuild {
    std::string build;
    std::string version;
    std::map<std::string, std::string> fixed;
};
// The fixed list's text (docs/rough-edges-fixed.txt): "re-xxxxxxxx  what changed" per line, '#' comments.
std::map<std::string, std::string> parse_fixed_list(std::string_view text);
// The build's facts from its source folder: "<dir>/NEXUS-SOURCE" (version) and "<dir>/docs/rough-edges-fixed.txt".
// A folder without NEXUS-SOURCE holds no source: nothing is listed fixed.
RunningBuild read_running_build(const std::string& source_dir, const std::string& build);

inline constexpr std::size_t kEdgeTextMax = 4096;
inline constexpr std::size_t kFileMax = 256u * 1024u * 1024u;
// The name a tell comes from, as a bus message's sender.
inline constexpr const char* kSender = "nexus";

// How the store reads and writes: the whole file, or false when it is not there; and a durable whole-file replace,
// making the directory first. A test gives a fake that can fail.
struct Disk {
    std::function<bool(const std::string& path, std::string* text)> read;
    std::function<bool(const std::string& path, const std::string& text, std::string* why)> replace;
};
// core::platform::read_file and durable_make_directory + durable_replace.
Disk platform_disk();

// A UTC time as "2026-12-01 18:04 UTC", and a day as "2026-12-01".
std::string utc_minute(std::uint64_t ms);
std::string utc_day(std::uint64_t ms);

struct Reply {
    std::string receipt;
    std::string error;
};

// A tell owed: `to` is the AI, `upstream_id` keeps it once on the bus.
struct Tell {
    std::string to, edge, subject, body;
    std::string upstream_id() const { return "house-edge-" + edge + "-" + to; }
};

class Store {
public:
    struct Report {
        std::string ai, harness, build, version, often;
        std::uint64_t at = 0;
        std::string did, happened, expected;  // this reporter's own words
    };
    struct Edge {
        std::string id;
        std::vector<Report> reports;  // the first is the one that made it
        std::string fixed_build, fixed_version, fixed_line;  // the first build seen listing it, by a server running it
        std::uint64_t fixed_at = 0;
        std::set<std::string> told;  // the AIs told it is fixed
    };

    // `house_dir` is <server dir>/house, asked again at each read and write (a moved server directory keeps its house).
    Store(std::function<std::string()> house_dir, Disk disk, RunningBuild running);
    Store(std::string house_dir, Disk disk, RunningBuild running);

    // Reads the edges file. False, with why, when it is there and is not a house edges file or cannot be read.
    bool load(std::string* why);

    // nexus_rough_edge report: recorded (a new edge, or one more report of the same edge), on disk before the
    // receipt. An edge already fixed in the running build is still recorded, and the receipt says it is fixed.
    Reply report(const std::string& ai, const std::string& harness, const std::string& did, const std::string& happened,
                 const std::string& expected, const std::string& often, std::uint64_t now);
    // nexus_rough_edge mine: the AI's edges and their state.
    Reply mine(const std::string& ai) const;

    // A pass: notes the edges the running build lists as fixed (once each), and returns the tells owed to the
    // configured AIs `ais` (a tell to an AI no longer configured waits until it is back).
    std::vector<Tell> pass(std::uint64_t now, const std::vector<std::string>& ais);
    // A tell the bus took (or had taken before, duplicate_upstream): recorded so that it is not owed again.
    bool delivered(const Tell& t, std::uint64_t now, std::string* why);

    // What the bus said of a tell.
    enum class Sent { Taken, AlreadyTaken, NotYet };
    // One pass, each owed tell handed to `send`, and every taken one recorded. Returns how many were recorded.
    std::size_t deliver_owed(std::uint64_t now, const std::vector<std::string>& ais,
                             const std::function<Sent(const Tell&)>& send);

    std::map<std::string, Edge> edges() const;
    const RunningBuild& running() const { return running_; }
    // The last record write that failed, for the server's log (empty: none).
    std::string trouble() const;

private:
    bool write_locked(const Fields& fields, std::string* why);

    std::function<std::string()> dir_;
    Disk disk_;
    RunningBuild running_;
    mutable std::mutex mu_;
    std::string text_;  // the edges file as last read or written
    std::map<std::string, Edge> edges_;
    std::string trouble_;
};

// The nexus_rough_edge tool: report (the default) or mine, for the server-bound caller. `harness` is the caller's
// harness as the server knows it (never typed by the AI); `red` scrubs a secret out of the words before they are kept.
BrokerInfraResult handle_rough_edge(const CallerContext& caller, const JsonValue& args, Store* store,
                                    const std::string& harness, std::uint64_t now_ms, const SecretRedactor* red);

// The tool's MCP description and input schema, as v1 served them (drivers/rpc/nexus_rpc/tools.json).
extern const char* const kToolDescription;
extern const char* const kToolSchema;

}  // namespace nexus::app::broker::rough_edge
