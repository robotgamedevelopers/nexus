// nexus_asked, nexus_rough_edge and nexus_source (docs/house.md). v1.0.80: drivers/rpc/nexus_rpc/house_tool.py checks a
// call, src/server/house.cpp (here house.h) keeps the house. Who asks is the bound caller, never a field.
#pragma once

#include "app/broker/house.h"
#include "app/broker/json.h"
#include "app/broker/ssh_github.h"
#include "app/broker/traits.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::broker {

struct BrokerConfig;
struct ToolSpec;

// The source of the running build, as nexus_source reads it.
struct SourceBinding {
    std::string dir;      // the staged folder that holds NEXUS-SOURCE; empty: this build has none
    std::string build;    // the build's id
    std::string version;  // empty: what NEXUS-SOURCE says
};

// One nexus_source call. It reads files (a grep, many), so a server runs it off its loop; `stop` ends a grep early.
// v1's limit on a grep and its words (drivers/claude/src/house.ts:40, 213-256).
inline constexpr std::uint64_t kSourceGrepMs = 2000;
inline constexpr const char* kSourceGrepTimedOut = "grep timed out after 2000 ms; narrow the pattern or the path.";

BrokerInfraResult source_call(const SourceBinding& source, const JsonValue& args, const std::atomic<bool>& stop);

class HouseTools {
public:
    explicit HouseTools(const BrokerConfig& cfg);
    ~HouseTools();

    // nexus_source is offered only when the build holds its source.
    void append(std::vector<ToolSpec>& tools) const;
    const SourceBinding& source() const { return source_; }

    // One nexus_asked or nexus_rough_edge call.
    BrokerInfraResult call(const CallerContext& caller, std::string_view tool, const JsonValue& args);

    // What House owes the AIs now, and one of them recorded as delivered (house.h).
    std::vector<house::Message> pass(std::uint64_t now, const std::vector<std::string>& ais);
    bool delivered(const house::Message& message, std::uint64_t now, std::string* why);
    // A turn of `ai` ended on the running build: well, or in a harness's own failure (house.h turnEnded).
    void turn_ended(const std::string& ai, bool ok) { if (house_) house_->turnEnded(ai, ok, now()); }

    // Tests: the server started again on another build, and the next record's write failing.
    void restart(house::Source running);
    void fail_next_write(std::string problem) { fail_next_ = std::move(problem); }

private:
    void open(std::uint64_t now);
    std::uint64_t now() const { return clock_ ? clock_() : 0; }

    ClockMsFn clock_;
    std::string dir_;
    std::uint64_t asked_every_days_ = 0;
    house::Source running_;
    SourceBinding source_;
    std::string fail_next_;
    std::unique_ptr<house::House> house_;  // null: no house is kept (no directory, or its files do not read)
};

}  // namespace nexus::app::broker
